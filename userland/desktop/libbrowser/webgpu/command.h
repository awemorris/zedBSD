/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of the stream: each is an operation of the device layer with
 * its arguments.  The page's thread puts them with webgpu_client_put (see
 * client.h) and the device's thread runs them with webgpu_dispatch.
 *
 * A pointer in a command points one level deep: to a tail of the record (see
 * stream.h), to an object handle, or to a block of memory the command owns.  A
 * block is freed when its command has run or is dropped.
 *
 * A new call of the device layer takes one operation here, one payload and one
 * row of the table in dispatch.c.
 */

#ifndef KEILAND_BROWSER_WEBGPU_COMMAND_H
#define KEILAND_BROWSER_WEBGPU_COMMAND_H

#include "webgpu/buffer.h"
#include "webgpu/copy.h"
#include "webgpu/device.h"
#include "webgpu/draw.h"
#include "webgpu/encoder.h"
#include "webgpu/group.h"
#include "webgpu/layout-object.h"
#include "webgpu/binder.h"
#include "webgpu/module.h"
#include "webgpu/pipeline.h"
#include "webgpu/render-pass.h"
#include "webgpu/sampler.h"
#include "webgpu/session.h"
#include "webgpu/stream.h"
#include "webgpu/texture-object.h"

#include <stddef.h>
#include <stdint.h>

/* The operations; the value is the index of the row of the table. */
enum webgpu_op {
	WEBGPU_OP_RELEASE,
	WEBGPU_OP_LABEL,
	WEBGPU_OP_ADAPTER,
	WEBGPU_OP_DEVICE,
	WEBGPU_OP_DEVICE_DESTROY,
	WEBGPU_OP_ERRORS_PUSH,
	WEBGPU_OP_ERRORS_POP,
	WEBGPU_OP_QUEUE_DONE,
	WEBGPU_OP_BUFFER,
	WEBGPU_OP_BUFFER_MAP,
	WEBGPU_OP_BUFFER_MAP_REFUSE,
	WEBGPU_OP_BUFFER_UNMAP,
	WEBGPU_OP_BUFFER_DESTROY,
	WEBGPU_OP_WRITE_BUFFER,
	WEBGPU_OP_TEXTURE,
	WEBGPU_OP_TEXTURE_DESTROY,
	WEBGPU_OP_VIEW,
	WEBGPU_OP_SAMPLER,
	WEBGPU_OP_QUERY_SET,
	WEBGPU_OP_QUERY_SET_DESTROY,
	WEBGPU_OP_GROUP_LAYOUT,
	WEBGPU_OP_PIPELINE_LAYOUT,
	WEBGPU_OP_GROUP,
	WEBGPU_OP_ENCODER,
	WEBGPU_OP_ENCODER_FINISH,
	WEBGPU_OP_COPY_BUFFER,
	WEBGPU_OP_CLEAR_BUFFER,
	WEBGPU_OP_DEBUG_PUSH,
	WEBGPU_OP_DEBUG_POP,
	WEBGPU_OP_DEBUG_MARKER,
	WEBGPU_OP_SUBMIT,
	WEBGPU_OP_MODULE,
	WEBGPU_OP_MODULE_INFO,
	WEBGPU_OP_COPY_BUFFER_TEXTURE,
	WEBGPU_OP_COPY_TEXTURE_BUFFER,
	WEBGPU_OP_COPY_TEXTURE,
	WEBGPU_OP_RESOLVE_QUERIES,
	WEBGPU_OP_WRITE_TEXTURE,
	WEBGPU_OP_COMPUTE_PIPELINE,
	WEBGPU_OP_COMPUTE_PIPELINE_ASYNC,
	WEBGPU_OP_PIPELINE_GROUP_LAYOUT,
	WEBGPU_OP_COMPUTE_PASS,
	WEBGPU_OP_COMPUTE_SET_PIPELINE,
	WEBGPU_OP_COMPUTE_SET_GROUP,
	WEBGPU_OP_COMPUTE_SET_IMMEDIATES,
	WEBGPU_OP_DISPATCH,
	WEBGPU_OP_DISPATCH_INDIRECT,
	WEBGPU_OP_COMPUTE_END,
	WEBGPU_OP_RENDER_PIPELINE,
	WEBGPU_OP_RENDER_PIPELINE_ASYNC,
	WEBGPU_OP_RENDER_PASS,
	WEBGPU_OP_SET_VIEWPORT,
	WEBGPU_OP_SET_SCISSOR,
	WEBGPU_OP_SET_BLEND_CONSTANT,
	WEBGPU_OP_SET_STENCIL_REFERENCE,
	WEBGPU_OP_BEGIN_OCCLUSION,
	WEBGPU_OP_END_OCCLUSION,
	WEBGPU_OP_RENDER_END,
	WEBGPU_OP_SET_RENDER_PIPELINE,
	WEBGPU_OP_SET_INDEX_BUFFER,
	WEBGPU_OP_SET_VERTEX_BUFFER,
	WEBGPU_OP_SET_RENDER_GROUP,
	WEBGPU_OP_SET_RENDER_IMMEDIATES,
	WEBGPU_OP_DRAW,
	WEBGPU_OP_DRAW_INDEXED,
	WEBGPU_OP_DRAW_INDIRECT,
	WEBGPU_OP_DRAW_INDEXED_INDIRECT,
	WEBGPU_OP_BUNDLE_ENCODER,
	WEBGPU_OP_BUNDLE_FINISH,
	WEBGPU_OP_EXECUTE_BUNDLES,
	WEBGPU_OP_COUNT
};

/* Memory from malloc that a command takes over. */
struct webgpu_block {
	void *bytes;
	uint64_t size;
};

/* The last hold of the page on a handle. */
struct webgpu_command_release {
	struct webgpu_object *object;
};

/* A new label of an object; the label is a tail. */
struct webgpu_command_label {
	struct webgpu_object *object;
	const char *label;
};

/* requestAdapter. */
struct webgpu_command_adapter {
	uint64_t promise;
};

/* requestDevice; the limits, the text of their names and the label are tails. */
struct webgpu_command_device {
	struct webgpu_device *device;
	uint64_t token;
	uint64_t promise;
	struct webgpu_device_descriptor descriptor;
};

/* GPUDevice.destroy. */
struct webgpu_command_device_destroy {
	struct webgpu_device *device;
};

/* pushErrorScope. */
struct webgpu_command_errors_push {
	struct webgpu_device *device;
	enum webgpu_error filter;
};

/* popErrorScope and onSubmittedWorkDone, which only answer a promise. */
struct webgpu_command_promise {
	struct webgpu_device *device;
	uint64_t promise;
};

/* createBuffer; the label is a tail. */
struct webgpu_command_buffer {
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	struct webgpu_buffer_descriptor descriptor;
};

/* mapAsync. */
struct webgpu_command_buffer_map {
	struct webgpu_buffer *buffer;
	uint32_t mode;
	uint64_t offset;
	uint64_t size;
	uint64_t promise;
};

/* unmap, with the bytes of a mapping for writing; and the error of a mapAsync the page's side refused, and destroy, which only name a buffer. */
struct webgpu_command_buffer_unmap {
	struct webgpu_buffer *buffer;
	uint64_t offset;
	struct webgpu_block data;
};

struct webgpu_command_buffer_name {
	struct webgpu_buffer *buffer;
};

/* writeBuffer; the bytes are a block of the command. */
struct webgpu_command_write_buffer {
	struct webgpu_device *device;
	struct webgpu_buffer *buffer;
	uint64_t offset;
	struct webgpu_block data;
};

/* createTexture; the view formats, which the putter bounds, and the label are tails. */
struct webgpu_command_texture {
	struct webgpu_device *device;
	struct webgpu_texture *texture;
	struct webgpu_texture_descriptor descriptor;
};

/* GPUTexture.destroy. */
struct webgpu_command_texture_destroy {
	struct webgpu_texture *texture;
};

/* createView; the label is a tail. */
struct webgpu_command_view {
	struct webgpu_texture *texture;
	struct webgpu_view *view;
	struct webgpu_view_descriptor descriptor;
};

/* createSampler; the label is a tail. */
struct webgpu_command_sampler {
	struct webgpu_device *device;
	struct webgpu_sampler *sampler;
	struct webgpu_sampler_descriptor descriptor;
};

/* createQuerySet; the label is a tail. */
struct webgpu_command_query_set {
	struct webgpu_device *device;
	struct webgpu_query_set *query_set;
	struct webgpu_query_set_descriptor descriptor;
};

/* GPUQuerySet.destroy. */
struct webgpu_command_query_set_destroy {
	struct webgpu_query_set *query_set;
};

/* createBindGroupLayout; the entries, which the putter bounds, and the label are tails. */
struct webgpu_command_group_layout {
	struct webgpu_device *device;
	struct webgpu_group_layout *layout;
	struct webgpu_group_layout_descriptor descriptor;
};

/* createPipelineLayout; the handles of the group layouts and the label are tails. */
struct webgpu_command_pipeline_layout {
	struct webgpu_device *device;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_pipeline_layout_descriptor descriptor;
};

/*
 * createBindGroup; the values, which the putter bounds and which hold the
 * handles of the resources, and the label are tails.
 */
struct webgpu_command_group {
	struct webgpu_device *device;
	struct webgpu_group *group;
	struct webgpu_group_layout *layout;
	const struct webgpu_binding_value *values;
	uint32_t count;
	const char *label;
};

/* createCommandEncoder; the label is a tail. */
struct webgpu_command_encoder {
	struct webgpu_device *device;
	struct webgpu_encoder *encoder;
	const char *label;
};

/* finish; the label of the command buffer is a tail. */
struct webgpu_command_finish {
	struct webgpu_encoder *encoder;
	struct webgpu_commands *commands;
	const char *label;
};

/* copyBufferToBuffer; has_size is 0 for a size left out. */
struct webgpu_command_copy_buffer {
	struct webgpu_encoder *encoder;
	struct webgpu_buffer *source;
	struct webgpu_buffer *target;
	uint64_t source_offset;
	uint64_t target_offset;
	uint64_t size;
	uint8_t has_size;
};

/* clearBuffer; has_size is 0 for a size left out. */
struct webgpu_command_clear_buffer {
	struct webgpu_encoder *encoder;
	struct webgpu_buffer *target;
	uint64_t offset;
	uint64_t size;
	uint8_t has_size;
};

/* pushDebugGroup, popDebugGroup and insertDebugMarker, of any recorder; the labels have no effect and are left out. */
struct webgpu_command_debug {
	struct webgpu_recorder *recorder;
};

/* submit; the handles of the command buffers are a tail. */
struct webgpu_command_submit {
	struct webgpu_device *device;
	struct webgpu_commands *const *commands;
	uint32_t count;
};

/* createShaderModule; the label is a tail, the source a block of the command which the module takes over. */
struct webgpu_command_module {
	struct webgpu_device *device;
	struct webgpu_module *module;
	const char *label;
	struct webgpu_block source;
};

/* getCompilationInfo. */
struct webgpu_command_module_info {
	struct webgpu_module *module;
	uint64_t promise;
};

/* copyBufferToTexture and copyTextureToBuffer: the two sides are named by the operation. */
struct webgpu_command_copy_texel {
	struct webgpu_encoder *encoder;
	struct webgpu_buffer_place buffer;
	struct webgpu_texture_place texture;
	struct webgpu_extent size;
};

/* copyTextureToTexture. */
struct webgpu_command_copy_texture {
	struct webgpu_encoder *encoder;
	struct webgpu_texture_place source;
	struct webgpu_texture_place target;
	struct webgpu_extent size;
};

/* resolveQuerySet. */
struct webgpu_command_resolve {
	struct webgpu_encoder *encoder;
	struct webgpu_query_set *query_set;
	struct webgpu_buffer *target;
	uint64_t offset;
	uint32_t first;
	uint32_t count;
};

/* writeTexture; the bytes are a block of the command, whose size the write takes as its data's. */
struct webgpu_command_write_texture {
	struct webgpu_device *device;
	struct webgpu_texture_write write;
	struct webgpu_block data;
};

/*
 * createComputePipeline and createComputePipelineAsync (promise 0 for the
 * former); the stage's text and constants and the label are tails.  layout is
 * NULL for "auto".
 */
struct webgpu_command_compute_pipeline {
	struct webgpu_device *device;
	struct webgpu_compute_pipeline *pipeline;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_stage_descriptor stage;
	uint64_t promise;
	const char *label;
};

/*
 * createRenderPipeline and createRenderPipelineAsync (promise 0 for the
 * former); the stages' texts and constants, the descriptor's buffers and
 * attributes and the label are tails.  layout is NULL for "auto"; the fragment
 * stage is used when the descriptor's fragment_given is not 0.
 */
struct webgpu_command_render_pipeline {
	struct webgpu_device *device;
	struct webgpu_render_pipeline *pipeline;
	struct webgpu_pipeline_layout *layout;
	struct webgpu_stage_descriptor vertex, fragment;
	struct webgpu_render_descriptor descriptor;
	uint64_t promise;
	const char *label;
};

/* getBindGroupLayout; the layout is the page's new handle. */
struct webgpu_command_pipeline_group_layout {
	struct webgpu_object *pipeline;
	struct webgpu_group_layout *layout;
	uint32_t index;
};

/* beginComputePass; the label is a tail.  timestamps says timestampWrites was given. */
struct webgpu_command_compute_pass {
	struct webgpu_encoder *encoder;
	struct webgpu_compute_pass *pass;
	const char *label;
	uint8_t timestamps;
};

/* setPipeline of a compute pass. */
struct webgpu_command_compute_pipeline_set {
	struct webgpu_compute_pass *pass;
	struct webgpu_compute_pipeline *pipeline;
};

/*
 * setBindGroup of a compute pass; group NULL clears the slot.  The dynamic
 * offsets, which the putter bounds, are a tail.
 */
struct webgpu_command_compute_group {
	struct webgpu_compute_pass *pass;
	struct webgpu_group *group;
	const uint32_t *offsets;
	uint32_t index;
	uint32_t count;
};

/* setImmediates of a compute pass; the bytes are not kept, so only their count is sent. */
struct webgpu_command_compute_immediates {
	struct webgpu_compute_pass *pass;
	uint64_t size;
	uint32_t offset;
};

/* dispatchWorkgroups. */
struct webgpu_command_dispatch {
	struct webgpu_compute_pass *pass;
	uint32_t count[3];
};

/* dispatchWorkgroupsIndirect. */
struct webgpu_command_dispatch_indirect {
	struct webgpu_compute_pass *pass;
	struct webgpu_buffer *buffer;
	uint64_t offset;
};

/* end of a compute pass. */
struct webgpu_command_compute_end {
	struct webgpu_compute_pass *pass;
};

/*
 * beginRenderPass; the color attachments, which the putter bounds and which
 * hold the handles of the views, and the label are tails.
 */
struct webgpu_command_render_pass {
	struct webgpu_encoder *encoder;
	struct webgpu_render_pass *pass;
	struct webgpu_render_pass_descriptor descriptor;
	const char *label;
};

/* setViewport. */
struct webgpu_command_viewport {
	struct webgpu_render_pass *pass;
	float x, y, width, height, min_depth, max_depth;
};

/* setScissorRect. */
struct webgpu_command_scissor {
	struct webgpu_render_pass *pass;
	uint32_t x, y, width, height;
};

/* setBlendConstant. */
struct webgpu_command_blend_constant {
	struct webgpu_render_pass *pass;
	double color[4];
};

/* setStencilReference and beginOcclusionQuery: value is the reference or the index. */
struct webgpu_command_render_value {
	struct webgpu_render_pass *pass;
	uint32_t value;
};

/* endOcclusionQuery and end of a render pass. */
struct webgpu_command_render_name {
	struct webgpu_render_pass *pass;
};

/*
 * What the stream needs to know of an operation: the size of its payload, what
 * runs it, where in the payload its block is (-1 for none), and whether it is
 * one the device's thread must have at once.
 */
struct webgpu_command_info {
	size_t size;
	void (*run)(struct webgpu_session *session, void *command);
	int block;
	uint8_t flush;
};

/* The table of the operations and running the chunks (dispatch.c). */
const struct webgpu_command_info *webgpu_command_info(enum webgpu_op op);
void webgpu_dispatch(struct webgpu_session *session, struct webgpu_chunk *chunk);
void webgpu_chunk_discard(struct webgpu_chunk *chunk);

/*
 * The drawing commands of a render pass or a render bundle encoder: the
 * recorder is either.
 */
struct webgpu_command_render_pipeline_set {
	struct webgpu_recorder *recorder;
	struct webgpu_render_pipeline *pipeline;
};

/* setIndexBuffer; has_size is 0 for a size left out. */
struct webgpu_command_index_buffer {
	struct webgpu_recorder *recorder;
	struct webgpu_buffer *buffer;
	uint64_t offset;
	uint64_t size;
	uint32_t format;		/* enum webgpu_index_format */
	uint32_t has_size;
};

/* setVertexBuffer; buffer NULL clears the slot, has_size is 0 for a size left out. */
struct webgpu_command_vertex_buffer {
	struct webgpu_recorder *recorder;
	struct webgpu_buffer *buffer;
	uint64_t offset;
	uint64_t size;
	uint32_t slot;
	uint32_t has_size;
};

/* setBindGroup; group NULL clears the slot, and the dynamic offsets are a tail. */
struct webgpu_command_render_group {
	struct webgpu_recorder *recorder;
	struct webgpu_group *group;
	const uint32_t *offsets;
	uint32_t index;
	uint32_t count;
};

/* setImmediates; the bytes are not kept, so only their count is sent. */
struct webgpu_command_render_immediates {
	struct webgpu_recorder *recorder;
	uint64_t size;
	uint32_t offset;
};

/* draw and drawIndexed: count is of vertices or indices; base_vertex is drawIndexed's. */
struct webgpu_command_draw {
	struct webgpu_recorder *recorder;
	uint32_t count;
	uint32_t instances;
	uint32_t first;
	int32_t base_vertex;
	uint32_t first_instance;
};

/* drawIndirect and drawIndexedIndirect. */
struct webgpu_command_draw_indirect {
	struct webgpu_recorder *recorder;
	struct webgpu_buffer *buffer;
	uint64_t offset;
};

/* createRenderBundleEncoder; the color formats and the label are tails. */
struct webgpu_command_bundle_encoder {
	struct webgpu_device *device;
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle_descriptor descriptor;
	const char *label;
};

/* finish of a render bundle encoder; the label is a tail. */
struct webgpu_command_bundle_finish {
	struct webgpu_bundle_encoder *encoder;
	struct webgpu_bundle *bundle;
	const char *label;
};

/* executeBundles; the handles of the bundles are a tail. */
struct webgpu_command_execute_bundles {
	struct webgpu_render_pass *pass;
	struct webgpu_bundle *const *bundles;
	uint32_t count;
};

#endif
