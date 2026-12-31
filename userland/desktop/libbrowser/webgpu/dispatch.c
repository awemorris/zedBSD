/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Running the commands of a chunk on the device's thread: a table with a row
 * for each operation, whose function calls the device layer.
 */

#include "webgpu/command.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static void webgpu_dispatch_release(struct webgpu_session *session, void *command);
static void webgpu_dispatch_label(struct webgpu_session *session, void *command);
static void webgpu_dispatch_adapter(struct webgpu_session *session, void *command);
static void webgpu_dispatch_device(struct webgpu_session *session, void *command);
static void webgpu_dispatch_device_destroy(struct webgpu_session *session, void *command);
static void webgpu_dispatch_errors_push(struct webgpu_session *session, void *command);
static void webgpu_dispatch_errors_pop(struct webgpu_session *session, void *command);
static void webgpu_dispatch_queue_done(struct webgpu_session *session, void *command);
static void webgpu_dispatch_buffer(struct webgpu_session *session, void *command);
static void webgpu_dispatch_buffer_map(struct webgpu_session *session, void *command);
static void webgpu_dispatch_buffer_map_refuse(struct webgpu_session *session, void *command);
static void webgpu_dispatch_buffer_unmap(struct webgpu_session *session, void *command);
static void webgpu_dispatch_buffer_destroy(struct webgpu_session *session, void *command);
static void webgpu_dispatch_write_buffer(struct webgpu_session *session, void *command);
static void webgpu_dispatch_texture(struct webgpu_session *session, void *command);
static void webgpu_dispatch_texture_destroy(struct webgpu_session *session, void *command);
static void webgpu_dispatch_view(struct webgpu_session *session, void *command);
static void webgpu_dispatch_sampler(struct webgpu_session *session, void *command);
static void webgpu_dispatch_query_set(struct webgpu_session *session, void *command);
static void webgpu_dispatch_query_set_destroy(struct webgpu_session *session, void *command);
static void webgpu_dispatch_group_layout(struct webgpu_session *session, void *command);
static void webgpu_dispatch_pipeline_layout(struct webgpu_session *session, void *command);
static void webgpu_dispatch_group(struct webgpu_session *session, void *command);
static void webgpu_dispatch_encoder(struct webgpu_session *session, void *command);
static void webgpu_dispatch_encoder_finish(struct webgpu_session *session, void *command);
static void webgpu_dispatch_copy_buffer(struct webgpu_session *session, void *command);
static void webgpu_dispatch_clear_buffer(struct webgpu_session *session, void *command);
static void webgpu_dispatch_debug_push(struct webgpu_session *session, void *command);
static void webgpu_dispatch_debug_pop(struct webgpu_session *session, void *command);
static void webgpu_dispatch_debug_marker(struct webgpu_session *session, void *command);
static void webgpu_dispatch_submit(struct webgpu_session *session, void *command);
static void webgpu_dispatch_module(struct webgpu_session *session, void *command);
static void webgpu_dispatch_module_info(struct webgpu_session *session, void *command);
static void webgpu_dispatch_copy_buffer_to_texture(struct webgpu_session *session, void *command);
static void webgpu_dispatch_copy_texture_to_buffer(struct webgpu_session *session, void *command);
static void webgpu_dispatch_copy_texture(struct webgpu_session *session, void *command);
static void webgpu_dispatch_resolve_queries(struct webgpu_session *session, void *command);
static void webgpu_dispatch_write_texture(struct webgpu_session *session, void *command);
static void webgpu_dispatch_compute_pipeline(struct webgpu_session *session, void *command);
static void webgpu_dispatch_pipeline_group_layout(struct webgpu_session *session, void *command);
static void webgpu_dispatch_compute_pass(struct webgpu_session *session, void *command);
static void webgpu_dispatch_compute_set_pipeline(struct webgpu_session *session, void *command);
static void webgpu_dispatch_compute_set_group(struct webgpu_session *session, void *command);
static void webgpu_dispatch_compute_set_immediates(struct webgpu_session *session, void *command);
static void webgpu_dispatch_dispatch(struct webgpu_session *session, void *command);
static void webgpu_dispatch_dispatch_indirect(struct webgpu_session *session, void *command);
static void webgpu_dispatch_compute_end(struct webgpu_session *session, void *command);
static void webgpu_dispatch_render_pipeline(struct webgpu_session *session, void *command);
static void webgpu_dispatch_render_pass(struct webgpu_session *session, void *command);
static void webgpu_dispatch_set_viewport(struct webgpu_session *session, void *command);
static void webgpu_dispatch_set_scissor(struct webgpu_session *session, void *command);
static void webgpu_dispatch_set_blend_constant(struct webgpu_session *session, void *command);
static void webgpu_dispatch_set_stencil_reference(struct webgpu_session *session, void *command);
static void webgpu_dispatch_begin_occlusion(struct webgpu_session *session, void *command);
static void webgpu_dispatch_end_occlusion(struct webgpu_session *session, void *command);
static void webgpu_dispatch_render_end(struct webgpu_session *session, void *command);
static void webgpu_dispatch_set_render_pipeline(struct webgpu_session *session, void *command);
static void webgpu_dispatch_set_index_buffer(struct webgpu_session *session, void *command);
static void webgpu_dispatch_set_vertex_buffer(struct webgpu_session *session, void *command);
static void webgpu_dispatch_set_render_group(struct webgpu_session *session, void *command);
static void webgpu_dispatch_set_render_immediates(struct webgpu_session *session, void *command);
static void webgpu_dispatch_draw(struct webgpu_session *session, void *command);
static void webgpu_dispatch_draw_indexed(struct webgpu_session *session, void *command);
static void webgpu_dispatch_draw_indirect(struct webgpu_session *session, void *command);
static void webgpu_dispatch_draw_indexed_indirect(struct webgpu_session *session, void *command);
static void webgpu_dispatch_bundle_encoder(struct webgpu_session *session, void *command);
static void webgpu_dispatch_bundle_finish(struct webgpu_session *session, void *command);
static void webgpu_dispatch_execute_bundles(struct webgpu_session *session, void *command);
static void webgpu_dispatch_free_block(const struct webgpu_command_info *info, const void *command);

/*
 * The operations in the order of enum webgpu_op.  The table is constant.  The
 * flush mark is on the calls after which a page waits for an answer.
 */
static const struct webgpu_command_info webgpu_command_table[WEBGPU_OP_COUNT] = {
	{sizeof(struct webgpu_command_release), webgpu_dispatch_release, -1, 0},
	{sizeof(struct webgpu_command_label), webgpu_dispatch_label, -1, 0},
	{sizeof(struct webgpu_command_adapter), webgpu_dispatch_adapter, -1, 1},
	{sizeof(struct webgpu_command_device), webgpu_dispatch_device, -1, 1},
	{sizeof(struct webgpu_command_device_destroy), webgpu_dispatch_device_destroy, -1, 0},
	{sizeof(struct webgpu_command_errors_push), webgpu_dispatch_errors_push, -1, 0},
	{sizeof(struct webgpu_command_promise), webgpu_dispatch_errors_pop, -1, 1},
	{sizeof(struct webgpu_command_promise), webgpu_dispatch_queue_done, -1, 1},
	{sizeof(struct webgpu_command_buffer), webgpu_dispatch_buffer, -1, 0},
	{sizeof(struct webgpu_command_buffer_map), webgpu_dispatch_buffer_map, -1, 1},
	{sizeof(struct webgpu_command_buffer_name), webgpu_dispatch_buffer_map_refuse, -1, 1},
	{sizeof(struct webgpu_command_buffer_unmap), webgpu_dispatch_buffer_unmap, (int)offsetof(struct webgpu_command_buffer_unmap, data), 0},
	{sizeof(struct webgpu_command_buffer_name), webgpu_dispatch_buffer_destroy, -1, 0},
	{sizeof(struct webgpu_command_write_buffer), webgpu_dispatch_write_buffer, (int)offsetof(struct webgpu_command_write_buffer, data), 0},
	{sizeof(struct webgpu_command_texture), webgpu_dispatch_texture, -1, 0},
	{sizeof(struct webgpu_command_texture_destroy), webgpu_dispatch_texture_destroy, -1, 0},
	{sizeof(struct webgpu_command_view), webgpu_dispatch_view, -1, 0},
	{sizeof(struct webgpu_command_sampler), webgpu_dispatch_sampler, -1, 0},
	{sizeof(struct webgpu_command_query_set), webgpu_dispatch_query_set, -1, 0},
	{sizeof(struct webgpu_command_query_set_destroy), webgpu_dispatch_query_set_destroy, -1, 0},
	{sizeof(struct webgpu_command_group_layout), webgpu_dispatch_group_layout, -1, 0},
	{sizeof(struct webgpu_command_pipeline_layout), webgpu_dispatch_pipeline_layout, -1, 0},
	{sizeof(struct webgpu_command_group), webgpu_dispatch_group, -1, 0},
	{sizeof(struct webgpu_command_encoder), webgpu_dispatch_encoder, -1, 0},
	{sizeof(struct webgpu_command_finish), webgpu_dispatch_encoder_finish, -1, 0},
	{sizeof(struct webgpu_command_copy_buffer), webgpu_dispatch_copy_buffer, -1, 0},
	{sizeof(struct webgpu_command_clear_buffer), webgpu_dispatch_clear_buffer, -1, 0},
	{sizeof(struct webgpu_command_debug), webgpu_dispatch_debug_push, -1, 0},
	{sizeof(struct webgpu_command_debug), webgpu_dispatch_debug_pop, -1, 0},
	{sizeof(struct webgpu_command_debug), webgpu_dispatch_debug_marker, -1, 0},
	{sizeof(struct webgpu_command_submit), webgpu_dispatch_submit, -1, 1},
	{sizeof(struct webgpu_command_module), webgpu_dispatch_module, (int)offsetof(struct webgpu_command_module, source), 0},
	{sizeof(struct webgpu_command_module_info), webgpu_dispatch_module_info, -1, 1},
	{sizeof(struct webgpu_command_copy_texel), webgpu_dispatch_copy_buffer_to_texture, -1, 0},
	{sizeof(struct webgpu_command_copy_texel), webgpu_dispatch_copy_texture_to_buffer, -1, 0},
	{sizeof(struct webgpu_command_copy_texture), webgpu_dispatch_copy_texture, -1, 0},
	{sizeof(struct webgpu_command_resolve), webgpu_dispatch_resolve_queries, -1, 0},
	{sizeof(struct webgpu_command_write_texture), webgpu_dispatch_write_texture, (int)offsetof(struct webgpu_command_write_texture, data), 0},
	{sizeof(struct webgpu_command_compute_pipeline), webgpu_dispatch_compute_pipeline, -1, 0},
	{sizeof(struct webgpu_command_compute_pipeline), webgpu_dispatch_compute_pipeline, -1, 1},
	{sizeof(struct webgpu_command_pipeline_group_layout), webgpu_dispatch_pipeline_group_layout, -1, 0},
	{sizeof(struct webgpu_command_compute_pass), webgpu_dispatch_compute_pass, -1, 0},
	{sizeof(struct webgpu_command_compute_pipeline_set), webgpu_dispatch_compute_set_pipeline, -1, 0},
	{sizeof(struct webgpu_command_compute_group), webgpu_dispatch_compute_set_group, -1, 0},
	{sizeof(struct webgpu_command_compute_immediates), webgpu_dispatch_compute_set_immediates, -1, 0},
	{sizeof(struct webgpu_command_dispatch), webgpu_dispatch_dispatch, -1, 0},
	{sizeof(struct webgpu_command_dispatch_indirect), webgpu_dispatch_dispatch_indirect, -1, 0},
	{sizeof(struct webgpu_command_compute_end), webgpu_dispatch_compute_end, -1, 0},
	{sizeof(struct webgpu_command_render_pipeline), webgpu_dispatch_render_pipeline, -1, 0},
	{sizeof(struct webgpu_command_render_pipeline), webgpu_dispatch_render_pipeline, -1, 1},
	{sizeof(struct webgpu_command_render_pass), webgpu_dispatch_render_pass, -1, 0},
	{sizeof(struct webgpu_command_viewport), webgpu_dispatch_set_viewport, -1, 0},
	{sizeof(struct webgpu_command_scissor), webgpu_dispatch_set_scissor, -1, 0},
	{sizeof(struct webgpu_command_blend_constant), webgpu_dispatch_set_blend_constant, -1, 0},
	{sizeof(struct webgpu_command_render_value), webgpu_dispatch_set_stencil_reference, -1, 0},
	{sizeof(struct webgpu_command_render_value), webgpu_dispatch_begin_occlusion, -1, 0},
	{sizeof(struct webgpu_command_render_name), webgpu_dispatch_end_occlusion, -1, 0},
	{sizeof(struct webgpu_command_render_name), webgpu_dispatch_render_end, -1, 0},
	{sizeof(struct webgpu_command_render_pipeline_set), webgpu_dispatch_set_render_pipeline, -1, 0},
	{sizeof(struct webgpu_command_index_buffer), webgpu_dispatch_set_index_buffer, -1, 0},
	{sizeof(struct webgpu_command_vertex_buffer), webgpu_dispatch_set_vertex_buffer, -1, 0},
	{sizeof(struct webgpu_command_render_group), webgpu_dispatch_set_render_group, -1, 0},
	{sizeof(struct webgpu_command_render_immediates), webgpu_dispatch_set_render_immediates, -1, 0},
	{sizeof(struct webgpu_command_draw), webgpu_dispatch_draw, -1, 0},
	{sizeof(struct webgpu_command_draw), webgpu_dispatch_draw_indexed, -1, 0},
	{sizeof(struct webgpu_command_draw_indirect), webgpu_dispatch_draw_indirect, -1, 0},
	{sizeof(struct webgpu_command_draw_indirect), webgpu_dispatch_draw_indexed_indirect, -1, 0},
	{sizeof(struct webgpu_command_bundle_encoder), webgpu_dispatch_bundle_encoder, -1, 0},
	{sizeof(struct webgpu_command_bundle_finish), webgpu_dispatch_bundle_finish, -1, 0},
	{sizeof(struct webgpu_command_execute_bundles), webgpu_dispatch_execute_bundles, -1, 0}
};

/*
 * Finds the row of an operation.
 */
const struct webgpu_command_info *
webgpu_command_info(
	enum webgpu_op op)
{
	assert(op < WEBGPU_OP_COUNT);

	/* The table is indexed by the operation. */
	return &webgpu_command_table[op];
}

/*
 * Runs the records of one chunk in order, frees the blocks they own and frees
 * the chunk.  Only the device's thread calls it.
 *
 * A module's errors are raised where it was made: every command but
 * createShaderModule, and the end of the chunk, first looks at the modules not
 * looked at yet.
 */
void
webgpu_dispatch(
	struct webgpu_session *session,
	struct webgpu_chunk *chunk)
{
	const struct webgpu_command_info *info;
	struct webgpu_record *record;
	void *command;
	size_t at;

	/* Each record in turn. */
	for (at = 0; at < chunk->used; at += (size_t)record->total) {
		record = webgpu_chunk_record(chunk, at);
		info = webgpu_command_info((enum webgpu_op)record->op);
		assert(record->payload == info->size);

		/* The errors of the modules made before come first. */
		if (record->op != WEBGPU_OP_MODULE)
			webgpu_session_settle(session);

		/* Runs the command, after which nothing reads its block. */
		command = record + 1;
		info->run(session, command);
		webgpu_dispatch_free_block(info, command);
	}

	/* A page that asks nothing more still hears of a module's error. */
	webgpu_session_settle(session);

	free(chunk);
}

/*
 * Frees a chunk that is not run, with the blocks its records own.
 */
void
webgpu_chunk_discard(
	struct webgpu_chunk *chunk)
{
	const struct webgpu_command_info *info;
	struct webgpu_record *record;
	size_t at;

	/* Only the blocks have to be freed besides the chunk itself. */
	for (at = 0; at < chunk->used; at += (size_t)record->total) {
		record = webgpu_chunk_record(chunk, at);
		info = webgpu_command_info((enum webgpu_op)record->op);
		webgpu_dispatch_free_block(info, record + 1);
	}

	free(chunk);
}

/* The page's last hold on a handle goes. */
static void
webgpu_dispatch_release(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_release *release;

	UNUSED_PARAMETER(session);

	/* The object goes when nothing else holds it. */
	release = command;
	webgpu_object_release(release->object);
}

/* Sets the label of an object. */
static void
webgpu_dispatch_label(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_label *label;

	UNUSED_PARAMETER(session);

	/* The label is in the record; the object keeps a copy. */
	label = command;
	webgpu_object_label(label->object, label->label);
}

/* Answers requestAdapter with what the session's adapter can do. */
static void
webgpu_dispatch_adapter(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_adapter *adapter;
	struct webgpu_capabilities *capabilities;
	struct webgpu_reply reply;

	/* The reply answers the promise. */
	adapter = command;
	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_ADAPTER;
	reply.token = adapter->promise;

	/* A lost session has no adapter to give. */
	if (session->lost != 0) {
		reply.error = WEBGPU_ERROR_INTERNAL;
		webgpu_session_reply(session, &reply);
		return;
	}

	/* The features and limits go with the reply. */
	capabilities = malloc(sizeof(*capabilities));
	if (capabilities == NULL) {
		reply.error = WEBGPU_ERROR_MEMORY;
		webgpu_session_reply(session, &reply);
		return;
	}

	capabilities->features = session->features;
	capabilities->limits = session->limits;
	reply.data = capabilities;
	reply.size = sizeof(*capabilities);
	webgpu_session_reply(session, &reply);
}

/* Opens the device of requestDevice. */
static void
webgpu_dispatch_device(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_device *open;

	/* The device layer answers the promise. */
	open = command;
	webgpu_device_open(session, open->device, open->token, open->promise, &open->descriptor);
}

/* Loses a device that the page destroyed. */
static void
webgpu_dispatch_device_destroy(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_device_destroy *destroy;

	UNUSED_PARAMETER(session);

	/* A device is lost only once, so a second destroy does nothing. */
	destroy = command;
	webgpu_device_lose(destroy->device, 1, "the device was destroyed");
}

/* Pushes an error scope. */
static void
webgpu_dispatch_errors_push(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_errors_push *push;

	UNUSED_PARAMETER(session);

	/* The scope catches one kind of error. */
	push = command;
	webgpu_errors_push(push->device, push->filter);
}

/* Pops an error scope. */
static void
webgpu_dispatch_errors_pop(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_promise *pop;

	UNUSED_PARAMETER(session);

	/* The device layer answers the promise. */
	pop = command;
	webgpu_errors_pop(pop->device, pop->promise);
}

/* Answers onSubmittedWorkDone when the work is over. */
static void
webgpu_dispatch_queue_done(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_promise *done;

	UNUSED_PARAMETER(session);

	/* The device layer waits for the serial. */
	done = command;
	webgpu_queue_done(done->device, done->promise);
}

/* Makes a buffer. */
static void
webgpu_dispatch_buffer(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_buffer *make;

	UNUSED_PARAMETER(session);

	/* The handle becomes a buffer of the device. */
	make = command;
	webgpu_buffer_create(make->device, make->buffer, &make->descriptor);
}

/* Asks for a mapping. */
static void
webgpu_dispatch_buffer_map(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_buffer_map *map;

	UNUSED_PARAMETER(session);

	/* The device layer answers the promise. */
	map = command;
	webgpu_buffer_map(map->buffer, map->mode, map->offset, map->size, map->promise);
}

/* Raises the error of a mapAsync on a buffer that is mapped or waiting for a map. */
static void
webgpu_dispatch_buffer_map_refuse(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_buffer_name *refused;
	char name[WEBGPU_NAME_ROOM];

	UNUSED_PARAMETER(session);

	/* The page has already rejected the promise. */
	refused = command;
	webgpu_object_name(&refused->buffer->object, name, sizeof(name));
	webgpu_report(refused->buffer->object.device, WEBGPU_ERROR_VALIDATION, "%s: mapAsync of a buffer that is mapped or waiting for a map", name);
}

/* Gives a mapping back. */
static void
webgpu_dispatch_buffer_unmap(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_buffer_unmap *unmap;

	UNUSED_PARAMETER(session);

	/* A mapping for reading comes with no bytes. */
	unmap = command;
	webgpu_buffer_unmap(unmap->buffer, unmap->offset, unmap->data.bytes, unmap->data.size);
}

/* Destroys a buffer. */
static void
webgpu_dispatch_buffer_destroy(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_buffer_name *destroy;

	UNUSED_PARAMETER(session);

	/* A second destroy does nothing. */
	destroy = command;
	webgpu_buffer_destroy(destroy->buffer);
}

/* Writes into a buffer in the order of the queue. */
static void
webgpu_dispatch_write_buffer(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_write_buffer *write;

	UNUSED_PARAMETER(session);

	/* The bytes belong to the command until it has run. */
	write = command;
	webgpu_queue_write_buffer(write->device, write->buffer, write->offset, write->data.bytes, write->data.size);
}

/* Makes a texture. */
static void
webgpu_dispatch_texture(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_texture *make;

	UNUSED_PARAMETER(session);

	/* The view formats and the label are in the record; the texture keeps copies. */
	make = command;
	webgpu_texture_create(make->device, make->texture, &make->descriptor);
}

/* Destroys a texture. */
static void
webgpu_dispatch_texture_destroy(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_texture_destroy *destroy;

	UNUSED_PARAMETER(session);

	/* A second destroy does nothing. */
	destroy = command;
	webgpu_texture_destroy(destroy->texture);
}

/* Makes a view of a texture. */
static void
webgpu_dispatch_view(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_view *make;

	UNUSED_PARAMETER(session);

	/* The handle becomes a view of the texture. */
	make = command;
	webgpu_view_create(make->texture, make->view, &make->descriptor);
}

/* Makes a sampler. */
static void
webgpu_dispatch_sampler(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_sampler *make;

	UNUSED_PARAMETER(session);

	/* The handle becomes a sampler of the device. */
	make = command;
	webgpu_sampler_create(make->device, make->sampler, &make->descriptor);
}

/* Makes a query set. */
static void
webgpu_dispatch_query_set(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_query_set *make;

	UNUSED_PARAMETER(session);

	/* The handle becomes a query set of the device. */
	make = command;
	webgpu_query_set_create(make->device, make->query_set, &make->descriptor);
}

/* Destroys a query set. */
static void
webgpu_dispatch_query_set_destroy(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_query_set_destroy *destroy;

	UNUSED_PARAMETER(session);

	/* A second destroy does nothing. */
	destroy = command;
	webgpu_query_set_destroy(destroy->query_set);
}

/* createBindGroupLayout. */
static void
webgpu_dispatch_group_layout(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_group_layout *create;

	UNUSED_PARAMETER(session);

	/* The device checks the entries and makes the layout. */
	create = command;
	webgpu_group_layout_create(create->device, create->layout, &create->descriptor);
}

/* createPipelineLayout. */
static void
webgpu_dispatch_pipeline_layout(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_pipeline_layout *create;

	UNUSED_PARAMETER(session);

	/* The device checks the group layouts and makes the pipeline layout. */
	create = command;
	webgpu_pipeline_layout_create(create->device, create->layout, &create->descriptor);
}

/* createBindGroup. */
static void
webgpu_dispatch_group(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_group *create;

	UNUSED_PARAMETER(session);

	/* The device checks each resource against its layout entry and makes the group. */
	create = command;
	webgpu_group_create(create->device, create->group, create->layout, create->values, create->count, create->label);
}

/* Makes a command encoder. */
static void
webgpu_dispatch_encoder(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_encoder *make;

	UNUSED_PARAMETER(session);

	/* The handle becomes an encoder of the device. */
	make = command;
	webgpu_encoder_create(make->device, make->encoder, make->label);
}

/* Finishes an encoder into a command buffer. */
static void
webgpu_dispatch_encoder_finish(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_finish *finish;

	UNUSED_PARAMETER(session);

	/* The handle becomes the command buffer. */
	finish = command;
	webgpu_encoder_finish(finish->encoder, finish->commands, finish->label);
}

/* Records a copy between buffers. */
static void
webgpu_dispatch_copy_buffer(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_copy_buffer *copy;

	UNUSED_PARAMETER(session);

	/* The encoder checks and records it. */
	copy = command;
	webgpu_encoder_copy_buffer(copy->encoder, copy->source, copy->source_offset, copy->target, copy->target_offset, copy->size, copy->has_size);
}

/* Records a clear of a buffer. */
static void
webgpu_dispatch_clear_buffer(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_clear_buffer *clear;

	UNUSED_PARAMETER(session);

	/* The encoder checks and records it. */
	clear = command;
	webgpu_encoder_clear_buffer(clear->encoder, clear->target, clear->offset, clear->size, clear->has_size);
}

/* Opens a debug group. */
static void
webgpu_dispatch_debug_push(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_debug *debug;

	UNUSED_PARAMETER(session);

	/* The recorder counts it. */
	debug = command;
	webgpu_recorder_push_group(debug->recorder);
}

/* Closes a debug group. */
static void
webgpu_dispatch_debug_pop(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_debug *debug;

	UNUSED_PARAMETER(session);

	/* There must be one to close. */
	debug = command;
	webgpu_recorder_pop_group(debug->recorder);
}

/* Takes a debug marker. */
static void
webgpu_dispatch_debug_marker(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_debug *debug;

	UNUSED_PARAMETER(session);

	/* The recorder only checks that it may take one. */
	debug = command;
	webgpu_recorder_marker(debug->recorder);
}

/* Submits command buffers to the queue. */
static void
webgpu_dispatch_submit(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_submit *submit;

	UNUSED_PARAMETER(session);

	/* The handles are in the record. */
	submit = command;
	webgpu_queue_submit(submit->device, submit->commands, submit->count);
}

/* Makes a shader module. */
static void
webgpu_dispatch_module(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_module *make;
	char *source;
	size_t length;

	UNUSED_PARAMETER(session);

	/* The module takes the source over, so the record has no block left to free. */
	make = command;
	source = make->source.bytes;
	length = (size_t)make->source.size;
	make->source.bytes = NULL;
	webgpu_module_create(make->device, make->module, source, length, make->label);
}

/* Answers getCompilationInfo. */
static void
webgpu_dispatch_module_info(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_module_info *info;

	UNUSED_PARAMETER(session);

	/* The device layer answers the promise. */
	info = command;
	webgpu_module_info(info->module, info->promise);
}

/* Records a copy from a buffer to a texture. */
static void
webgpu_dispatch_copy_buffer_to_texture(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_copy_texel *copy;

	UNUSED_PARAMETER(session);

	/* The encoder checks and records it. */
	copy = command;
	webgpu_encoder_copy_buffer_to_texture(copy->encoder, &copy->buffer, &copy->texture, &copy->size);
}

/* Records a copy from a texture to a buffer. */
static void
webgpu_dispatch_copy_texture_to_buffer(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_copy_texel *copy;

	UNUSED_PARAMETER(session);

	/* The encoder checks and records it. */
	copy = command;
	webgpu_encoder_copy_texture_to_buffer(copy->encoder, &copy->texture, &copy->buffer, &copy->size);
}

/* Records a copy between textures. */
static void
webgpu_dispatch_copy_texture(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_copy_texture *copy;

	UNUSED_PARAMETER(session);

	/* The encoder checks and records it. */
	copy = command;
	webgpu_encoder_copy_texture(copy->encoder, &copy->source, &copy->target, &copy->size);
}

/* Records a resolve of queries. */
static void
webgpu_dispatch_resolve_queries(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_resolve *resolve;

	UNUSED_PARAMETER(session);

	/* The encoder checks and records it. */
	resolve = command;
	webgpu_encoder_resolve_queries(resolve->encoder, resolve->query_set, resolve->first, resolve->count, resolve->target, resolve->offset);
}

/* Writes into a texture in the order of the queue. */
static void
webgpu_dispatch_write_texture(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_write_texture *write;

	UNUSED_PARAMETER(session);

	/* The data is the block, and the write has its size. */
	write = command;
	write->write.bytes = write->data.size;
	webgpu_queue_write_texture(write->device, &write->write, write->data.bytes);
}

/* Makes a compute pipeline. */
static void
webgpu_dispatch_compute_pipeline(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_compute_pipeline *make;

	UNUSED_PARAMETER(session);

	/* The device layer checks and makes it. */
	make = command;
	webgpu_compute_pipeline_create(make->device, make->pipeline, make->layout, &make->stage, make->label, make->promise);
}

/* Answers getBindGroupLayout. */
static void
webgpu_dispatch_pipeline_group_layout(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_pipeline_group_layout *get;

	UNUSED_PARAMETER(session);

	/* The device layer fills the handle. */
	get = command;
	webgpu_pipeline_group_layout(get->pipeline, get->index, get->layout);
}

/* createRenderPipeline and createRenderPipelineAsync. */
static void
webgpu_dispatch_render_pipeline(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_render_pipeline *create;
	const struct webgpu_stage_descriptor *fragment;

	UNUSED_PARAMETER(session);

	/* The pipeline is checked, translated and made, and answers its promise. */
	create = command;
	fragment = NULL;
	if (create->descriptor.fragment_given != 0U)
		fragment = &create->fragment;

	webgpu_render_pipeline_create(create->device, create->pipeline, create->layout, &create->vertex, fragment, &create->descriptor, create->label, create->promise);
}

/* Begins a compute pass. */
static void
webgpu_dispatch_compute_pass(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_compute_pass *begin;

	UNUSED_PARAMETER(session);

	/* The handle becomes a pass of the encoder. */
	begin = command;
	webgpu_compute_pass_begin(begin->encoder, begin->pass, begin->label, begin->timestamps);
}

/* Sets the pipeline of a compute pass. */
static void
webgpu_dispatch_compute_set_pipeline(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_compute_pipeline_set *set;

	UNUSED_PARAMETER(session);

	/* The pass checks it. */
	set = command;
	webgpu_compute_pass_set_pipeline(set->pass, set->pipeline);
}

/* Sets a bind group of a compute pass. */
static void
webgpu_dispatch_compute_set_group(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_compute_group *set;

	UNUSED_PARAMETER(session);

	/* The pass keeps it in the list of its encoder. */
	set = command;
	webgpu_binder_set(&set->pass->binder, &set->pass->recorder, &set->pass->encoder->steps, set->index, set->group, set->offsets, set->count);
}

/* Sets immediate data of a compute pass. */
static void
webgpu_dispatch_compute_set_immediates(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_compute_immediates *set;

	UNUSED_PARAMETER(session);

	/* Only the range is checked. */
	set = command;
	webgpu_binder_immediates(&set->pass->recorder, set->offset, set->size);
}

/* Records a dispatch. */
static void
webgpu_dispatch_dispatch(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_dispatch *run;

	UNUSED_PARAMETER(session);

	/* The pass checks and records it. */
	run = command;
	webgpu_compute_pass_dispatch(run->pass, run->count[0], run->count[1], run->count[2]);
}

/* Records a dispatch whose counts are in a buffer. */
static void
webgpu_dispatch_dispatch_indirect(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_dispatch_indirect *run;

	UNUSED_PARAMETER(session);

	/* The pass checks and records it. */
	run = command;
	webgpu_compute_pass_dispatch_indirect(run->pass, run->buffer, run->offset);
}

/* Ends a compute pass. */
static void
webgpu_dispatch_compute_end(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_compute_end *end;

	UNUSED_PARAMETER(session);

	/* The encoder is unlocked. */
	end = command;
	webgpu_compute_pass_end(end->pass);
}

/* Begins a render pass. */
static void
webgpu_dispatch_render_pass(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_render_pass *begin;

	UNUSED_PARAMETER(session);

	begin = command;
	webgpu_render_pass_begin(begin->encoder, begin->pass, &begin->descriptor, begin->label);
}

/* Sets the viewport of a render pass. */
static void
webgpu_dispatch_set_viewport(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_viewport *set;

	UNUSED_PARAMETER(session);

	set = command;
	webgpu_render_pass_set_viewport(set->pass, set->x, set->y, set->width, set->height, set->min_depth, set->max_depth);
}

/* Sets the scissor rectangle of a render pass. */
static void
webgpu_dispatch_set_scissor(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_scissor *set;

	UNUSED_PARAMETER(session);

	set = command;
	webgpu_render_pass_set_scissor(set->pass, set->x, set->y, set->width, set->height);
}

/* Sets the blend constant of a render pass. */
static void
webgpu_dispatch_set_blend_constant(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_blend_constant *set;

	UNUSED_PARAMETER(session);

	set = command;
	webgpu_render_pass_set_blend_constant(set->pass, set->color);
}

/* Sets the stencil reference of a render pass. */
static void
webgpu_dispatch_set_stencil_reference(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_render_value *set;

	UNUSED_PARAMETER(session);

	set = command;
	webgpu_render_pass_set_stencil_reference(set->pass, set->value);
}

/* Begins an occlusion query. */
static void
webgpu_dispatch_begin_occlusion(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_render_value *begin;

	UNUSED_PARAMETER(session);

	begin = command;
	webgpu_render_pass_begin_occlusion(begin->pass, begin->value);
}

/* Ends the open occlusion query. */
static void
webgpu_dispatch_end_occlusion(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_render_name *end;

	UNUSED_PARAMETER(session);

	end = command;
	webgpu_render_pass_end_occlusion(end->pass);
}

/* Ends a render pass. */
static void
webgpu_dispatch_render_end(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_render_name *end;

	UNUSED_PARAMETER(session);

	end = command;
	webgpu_render_pass_end(end->pass);
}

/* Sets the pipeline of a render pass or bundle. */
static void
webgpu_dispatch_set_render_pipeline(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_render_pipeline_set *set;
	struct webgpu_drawer *drawer;

	UNUSED_PARAMETER(session);

	set = command;
	drawer = webgpu_drawer_of(set->recorder);
	webgpu_draw_set_pipeline(drawer, set->pipeline);
}

/* Sets the index buffer of a render pass or bundle. */
static void
webgpu_dispatch_set_index_buffer(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_index_buffer *set;
	struct webgpu_drawer *drawer;

	UNUSED_PARAMETER(session);

	set = command;
	drawer = webgpu_drawer_of(set->recorder);
	webgpu_draw_set_index_buffer(drawer, set->buffer, (enum webgpu_index_format)set->format, set->offset, set->has_size != 0U, set->size);
}

/* Sets a vertex buffer of a render pass or bundle. */
static void
webgpu_dispatch_set_vertex_buffer(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_vertex_buffer *set;
	struct webgpu_drawer *drawer;

	UNUSED_PARAMETER(session);

	set = command;
	drawer = webgpu_drawer_of(set->recorder);
	webgpu_draw_set_vertex_buffer(drawer, set->slot, set->buffer, set->offset, set->has_size != 0U, set->size);
}

/* Sets a bind group of a render pass or bundle. */
static void
webgpu_dispatch_set_render_group(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_render_group *set;
	struct webgpu_drawer *drawer;

	UNUSED_PARAMETER(session);

	set = command;
	drawer = webgpu_drawer_of(set->recorder);
	webgpu_draw_set_bind_group(drawer, set->index, set->group, set->offsets, set->count);
}

/* Sets immediate data of a render pass or bundle. */
static void
webgpu_dispatch_set_render_immediates(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_render_immediates *set;

	UNUSED_PARAMETER(session);

	/* Only the range is checked. */
	set = command;
	webgpu_binder_immediates(set->recorder, set->offset, set->size);
}

/* Records a draw. */
static void
webgpu_dispatch_draw(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_draw *draw;
	struct webgpu_drawer *drawer;

	UNUSED_PARAMETER(session);

	draw = command;
	drawer = webgpu_drawer_of(draw->recorder);
	webgpu_draw(drawer, draw->count, draw->instances, draw->first, draw->first_instance);
}

/* Records an indexed draw. */
static void
webgpu_dispatch_draw_indexed(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_draw *draw;
	struct webgpu_drawer *drawer;

	UNUSED_PARAMETER(session);

	draw = command;
	drawer = webgpu_drawer_of(draw->recorder);
	webgpu_draw_indexed(drawer, draw->count, draw->instances, draw->first, draw->base_vertex, draw->first_instance);
}

/* Records an indirect draw. */
static void
webgpu_dispatch_draw_indirect(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_draw_indirect *draw;
	struct webgpu_drawer *drawer;

	UNUSED_PARAMETER(session);

	draw = command;
	drawer = webgpu_drawer_of(draw->recorder);
	webgpu_draw_indirect(drawer, draw->buffer, draw->offset);
}

/* Records an indirect indexed draw. */
static void
webgpu_dispatch_draw_indexed_indirect(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_draw_indirect *draw;
	struct webgpu_drawer *drawer;

	UNUSED_PARAMETER(session);

	draw = command;
	drawer = webgpu_drawer_of(draw->recorder);
	webgpu_draw_indexed_indirect(drawer, draw->buffer, draw->offset);
}

/* Makes a render bundle encoder. */
static void
webgpu_dispatch_bundle_encoder(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_bundle_encoder *make;

	UNUSED_PARAMETER(session);

	make = command;
	webgpu_bundle_encoder_create(make->device, make->encoder, &make->descriptor, make->label);
}

/* Finishes a render bundle. */
static void
webgpu_dispatch_bundle_finish(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_bundle_finish *finish;

	UNUSED_PARAMETER(session);

	finish = command;
	webgpu_bundle_finish(finish->encoder, finish->bundle, finish->label);
}

/* Executes bundles in a render pass. */
static void
webgpu_dispatch_execute_bundles(
	struct webgpu_session *session,
	void *command)
{
	struct webgpu_command_execute_bundles *execute;

	UNUSED_PARAMETER(session);

	execute = command;
	webgpu_render_pass_execute_bundles(execute->pass, execute->bundles, execute->count);
}

/* Frees the block of a command, if its operation has one. */
static void
webgpu_dispatch_free_block(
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
