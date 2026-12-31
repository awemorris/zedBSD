/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The render pass of WebGPU's device layer: beginRenderPass, the state
 * commands (viewport, scissor rect, blend constant, stencil reference), the
 * occlusion queries and end.  The attachments' rules are in
 * render-attachment.c.
 *
 * Each command is checked here and recorded as a step of the encoder's list.
 * A pass that breaks a rule keeps the first sentence of what was wrong, which
 * end hands to the encoder.
 */

#include "webgpu/render-pass.h"

#include "webgpu/device.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void webgpu_render_pass_start(struct webgpu_render_pass *pass, const struct webgpu_render_pass_descriptor *descriptor);
static void webgpu_render_pass_record(struct webgpu_render_pass *pass, struct webgpu_step *step, const char *command);
static const char *webgpu_render_pass_refusal(const struct webgpu_render_pass *pass);

/*
 * beginRenderPass: makes the pass of a handle the page made, locks its encoder
 * and checks the attachments.  A pass that is refused is invalid, and its end
 * breaks the encoder.
 */
void
webgpu_render_pass_begin(
	struct webgpu_encoder *encoder,
	struct webgpu_render_pass *pass,
	const struct webgpu_render_pass_descriptor *descriptor,
	const char *label)
{
	struct webgpu_device *device;
	enum webgpu_recorder_state state;
	int open;

	/* The handle the page made is of a render pass. */
	assert(pass->recorder.object.kind == WEBGPU_KIND_RENDER_PASS);

	/* The pass holds its device and has its number; it starts open and holds its encoder. */
	device = encoder->recorder.object.device;
	webgpu_object_begin(&pass->recorder.object, device, label);
	pass->recorder.state = WEBGPU_RECORDER_OPEN;
	webgpu_object_hold(&encoder->recorder.object);
	pass->encoder = encoder;
	webgpu_drawer_init(&pass->drawer, &pass->recorder, &encoder->steps, &pass->targets);

	/* An encoder that is not open refuses, and the pass is invalid. */
	state = encoder->recorder.state;
	open = webgpu_recorder_open(&encoder->recorder);
	if (state != WEBGPU_RECORDER_OPEN) {
		pass->recorder.object.invalid = 1;
		return;
	}

	/* An open encoder is locked until the pass ends, even when it is broken already. */
	encoder->recorder.state = WEBGPU_RECORDER_LOCKED;
	if (open == 0 || device->lost != 0) {
		pass->recorder.object.invalid = 1;
		return;
	}

	/* The rules of the descriptor. */
	webgpu_render_pass_start(pass, descriptor);
}

/*
 * setViewport: the part of the attachments that the clip space maps to, and
 * the range of depth.
 */
void
webgpu_render_pass_set_viewport(
	struct webgpu_render_pass *pass,
	float x,
	float y,
	float width,
	float height,
	float min_depth,
	float max_depth)
{
	struct webgpu_step step;
	double most;
	double range;
	int open;
	int inside;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* The corners stay within twice the largest texture and the depths within 0 and 1; a NaN fails. */
	most = (double)pass->recorder.object.device->limits.max_texture_dimension_2d;
	range = most * 2.0;
	inside = (double)x >= -range && (double)y >= -range &&
		 width >= 0.0f && (double)width <= most && height >= 0.0f && (double)height <= most &&
		 (double)x + (double)width <= range - 1.0 && (double)y + (double)height <= range - 1.0 &&
		 min_depth >= 0.0f && min_depth <= 1.0f && max_depth >= 0.0f && max_depth <= 1.0f && min_depth <= max_depth;
	if (inside == 0) {
		webgpu_recorder_fail(&pass->recorder, "setViewport: the viewport is out of range");
		return;
	}

	/* The values as given. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_SET_VIEWPORT;
	step.u.viewport.x = x;
	step.u.viewport.y = y;
	step.u.viewport.width = width;
	step.u.viewport.height = height;
	step.u.viewport.min_depth = min_depth;
	step.u.viewport.max_depth = max_depth;
	webgpu_render_pass_record(pass, &step, "setViewport");
}

/*
 * setScissorRect: the rectangle outside of which nothing is drawn.
 */
void
webgpu_render_pass_set_scissor(
	struct webgpu_render_pass *pass,
	uint32_t x,
	uint32_t y,
	uint32_t width,
	uint32_t height)
{
	struct webgpu_step step;
	int open;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* It lies within the attachments. */
	if ((uint64_t)x + width > pass->size.width || (uint64_t)y + height > pass->size.height) {
		webgpu_recorder_fail(&pass->recorder, "setScissorRect: the rectangle goes past the attachments");
		return;
	}

	/* The rectangle as given. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_SET_SCISSOR;
	step.u.scissor.x = x;
	step.u.scissor.y = y;
	step.u.scissor.width = width;
	step.u.scissor.height = height;
	webgpu_render_pass_record(pass, &step, "setScissorRect");
}

/*
 * setBlendConstant: the color the constant blend factors read; color is four
 * finite values.
 */
void
webgpu_render_pass_set_blend_constant(
	struct webgpu_render_pass *pass,
	const double *color)
{
	struct webgpu_step step;
	int open;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* The color as given. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_SET_BLEND_CONSTANT;
	memcpy(step.u.blend.color, color, sizeof(step.u.blend.color));
	webgpu_render_pass_record(pass, &step, "setBlendConstant");
}

/*
 * setStencilReference: the value the stencil test compares with and replace
 * writes.
 */
void
webgpu_render_pass_set_stencil_reference(
	struct webgpu_render_pass *pass,
	uint32_t reference)
{
	struct webgpu_step step;
	int open;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* The reference as given. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_SET_STENCIL_REFERENCE;
	step.u.reference = reference;
	webgpu_render_pass_record(pass, &step, "setStencilReference");
}

/*
 * beginOcclusionQuery: starts the query of an index of the pass's set, which
 * the pass has not used yet.
 */
void
webgpu_render_pass_begin_occlusion(
	struct webgpu_render_pass *pass,
	uint32_t index)
{
	struct webgpu_step step;
	uint8_t bit;
	int open;
	int error;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* The set, the index, the index not used and no query open. */
	if (pass->occlusion == NULL) {
		webgpu_recorder_fail(&pass->recorder, "beginOcclusionQuery: the pass has no occlusionQuerySet");
		return;
	}

	/* An index of the set. */
	if (index >= pass->occlusion->count) {
		webgpu_recorder_fail(&pass->recorder, "beginOcclusionQuery: the index is past the query set");
		return;
	}

	/* A query of an index is begun once in a pass. */
	bit = (uint8_t)(1U << (index % 8U));
	if ((pass->queried[index / 8U] & bit) != 0U) {
		webgpu_recorder_fail(&pass->recorder, "beginOcclusionQuery: the index was used in this pass already");
		return;
	}

	/* One query at a time. */
	if (pass->querying != 0U) {
		webgpu_recorder_fail(&pass->recorder, "beginOcclusionQuery: a query is open already");
		return;
	}

	/* Only now is the set used by the list, which a submit checks. */
	error = webgpu_steps_use(&pass->encoder->steps, &pass->occlusion->object);
	if (error != 0) {
		webgpu_recorder_fail(&pass->recorder, "beginOcclusionQuery: out of memory");
		return;
	}

	/* The query is open from here. */
	pass->record->query_set = pass->occlusion;
	pass->queried[index / 8U] |= bit;
	pass->querying = 1;
	pass->query = index;

	/* Its step. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_BEGIN_OCCLUSION;
	step.u.query = index;
	webgpu_render_pass_record(pass, &step, "beginOcclusionQuery");
}

/*
 * endOcclusionQuery: ends the open query.
 */
void
webgpu_render_pass_end_occlusion(
	struct webgpu_render_pass *pass)
{
	struct webgpu_step step;
	int open;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* There must be a query to end. */
	if (pass->querying == 0U) {
		webgpu_recorder_fail(&pass->recorder, "endOcclusionQuery: no query is open");
		return;
	}

	/* No query is open any more. */
	pass->querying = 0;

	/* The step names the query that ends. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_END_OCCLUSION;
	step.u.query = pass->query;
	webgpu_render_pass_record(pass, &step, "endOcclusionQuery");
}

/*
 * end: unlocks the encoder and closes the pass in its list, giving the pass's
 * usage scope to its record.  A pass that is broken or left unfinished breaks
 * the encoder; a pass that is not the one locking its encoder raises a
 * validation error.
 */
void
webgpu_render_pass_end(
	struct webgpu_render_pass *pass)
{
	struct webgpu_encoder *encoder;
	struct webgpu_step step;
	const char *refusal;
	char name[WEBGPU_NAME_ROOM];
	int error;

	/* The pass must be open and its encoder locked. */
	encoder = pass->encoder;
	if (pass->recorder.state != WEBGPU_RECORDER_OPEN || encoder->recorder.state != WEBGPU_RECORDER_LOCKED) {
		webgpu_object_name(&pass->recorder.object, name, sizeof(name));
		webgpu_report(pass->recorder.object.device, WEBGPU_ERROR_VALIDATION, "%s: end: the pass is not open", name);
		return;
	}

	/* The pass is over and its encoder takes commands again. */
	pass->recorder.state = WEBGPU_RECORDER_ENDED;
	encoder->recorder.state = WEBGPU_RECORDER_OPEN;

	/* What was wrong with the pass is the encoder's from now on. */
	refusal = webgpu_render_pass_refusal(pass);
	if (refusal != NULL) {
		webgpu_recorder_fail(&encoder->recorder, "%s", refusal);
		return;
	}

	/* The record keeps what the pass used as a whole; then the list closes it. */
	pass->record->scope = pass->drawer.scope;
	pass->drawer.scope = NULL;

	/* The end of the pass in the list. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_END_RENDER;
	error = webgpu_steps_add(&encoder->steps, &step);
	if (error != 0)
		webgpu_recorder_fail(&encoder->recorder, "end: out of memory");
}

/*
 * Releases what a render pass owns at its last hold.
 */
void
webgpu_render_pass_free(
	struct webgpu_object *object)
{
	struct webgpu_render_pass *pass;

	/* The object is the first member of the recorder, which is the first of the pass. */
	pass = (struct webgpu_render_pass *)object;

	/* The mistake, the scope end did not give away, the queries and their set, and the hold of the encoder; a pass never begun has none. */
	free(pass->recorder.mistake);
	webgpu_scope_free(pass->drawer.scope);
	free(pass->queried);
	if (pass->occlusion != NULL)
		webgpu_object_release(&pass->occlusion->object);
	if (pass->encoder != NULL)
		webgpu_object_release(&pass->encoder->recorder.object);
}

/*
 * The part of beginRenderPass that an open pass of an open encoder reaches:
 * the descriptor's rules, the record, its BEGIN_RENDER step, the scope of the
 * attachments and the queries.  What fails breaks the pass.
 */
static void
webgpu_render_pass_start(
	struct webgpu_render_pass *pass,
	const struct webgpu_render_pass_descriptor *descriptor)
{
	struct webgpu_device *device;
	struct webgpu_query_set *occlusion;
	struct webgpu_pass_record *record;
	struct webgpu_step step;
	char text[WEBGPU_ERROR_ROOM];
	int usable;
	int error;

	/* No device of this browser has timestamp queries. */
	if (descriptor->timestamps != 0U) {
		webgpu_recorder_fail(&pass->recorder, "beginRenderPass: timestampWrites needs the timestamp-query feature, which is not enabled");
		return;
	}

	/* The record of what the pass draws into. */
	device = pass->recorder.object.device;
	record = calloc(1, sizeof(*record));
	if (record == NULL) {
		webgpu_recorder_fail(&pass->recorder, "beginRenderPass: out of memory");
		return;
	}

	/* The attachments. */
	error = webgpu_pass_attachments(device, &pass->encoder->steps, descriptor, record, text, sizeof(text));
	if (error == ENOMEM) {
		webgpu_recorder_fail(&pass->recorder, "beginRenderPass: out of memory");
		webgpu_pass_record_free(record);
		return;
	}

	/* Any other refusal says what was wrong. */
	if (error != 0) {
		webgpu_recorder_fail(&pass->recorder, "beginRenderPass: %s", text);
		webgpu_pass_record_free(record);
		return;
	}

	/* The set of the occlusion queries, which must be a good one of them. */
	occlusion = descriptor->occlusion;
	if (occlusion != NULL) {
		usable = webgpu_object_usable(&occlusion->object, device);
		if (usable == 0 || occlusion->type != WEBGPU_QUERY_OCCLUSION) {
			webgpu_recorder_fail(&pass->recorder, "beginRenderPass: the occlusionQuerySet is invalid or not one of occlusion queries");
			webgpu_pass_record_free(record);
			return;
		}

		/* A bit for each query, and one byte so that a set of none has some. */
		pass->queried = calloc(((size_t)occlusion->count + 7U) / 8U + 1U, 1);
		if (pass->queried == NULL) {
			webgpu_recorder_fail(&pass->recorder, "beginRenderPass: out of memory");
			webgpu_pass_record_free(record);
			return;
		}
	}

	/* The uses of the attachments start the scope of the whole pass. */
	error = webgpu_pass_scope(record, &pass->drawer.scope);
	if (error != 0) {
		webgpu_recorder_fail(&pass->recorder, "beginRenderPass: out of memory");
		webgpu_pass_record_free(record);
		return;
	}

	/* The list owns the record from here. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_BEGIN_RENDER;
	step.u.begin_render.record = record;
	error = webgpu_steps_add(&pass->encoder->steps, &step);
	if (error != 0) {
		webgpu_recorder_fail(&pass->recorder, "beginRenderPass: out of memory");
		webgpu_pass_record_free(record);
		return;
	}

	/* What the later commands of the pass are checked against. */
	pass->record = record;
	pass->targets = record->targets;
	pass->size = record->size;
	pass->most_draws = descriptor->max_draws;
	pass->occlusion = occlusion;

	/* The page may drop the set while the pass is open; the list holds it only once a query begins. */
	if (occlusion != NULL)
		webgpu_object_hold(&occlusion->object);

	pass->drawer.depth_read_only = descriptor->depth.view != NULL && descriptor->depth.depth_read_only != 0U;
	pass->drawer.stencil_read_only = descriptor->depth.view != NULL && descriptor->depth.stencil_read_only != 0U;
}

/* Appends a step of the pass to its encoder's list. */
static void
webgpu_render_pass_record(
	struct webgpu_render_pass *pass,
	struct webgpu_step *step,
	const char *command)
{
	int error;

	/* Without room the pass is broken. */
	error = webgpu_steps_add(&pass->encoder->steps, step);
	if (error != 0)
		webgpu_recorder_fail(&pass->recorder, "%s: out of memory", command);
}

/* Tells why end breaks the encoder; NULL when it does not. */
static const char *
webgpu_render_pass_refusal(
	const struct webgpu_render_pass *pass)
{
	int failed;

	/* A broken pass says what broke it. */
	if (pass->recorder.object.invalid != 0) {
		if (pass->recorder.mistake != NULL)
			return pass->recorder.mistake;

		/* Without memory for the sentence, this one. */
		return "the render pass is invalid";
	}

	/* The uses of the whole pass can be together. */
	failed = webgpu_scope_failed(pass->drawer.scope);
	if (failed != 0)
		return "end: a resource is used in two ways in the render pass";

	/* Nothing is left open, and the draws are within their limit. */
	if (pass->recorder.groups != 0)
		return "end: a debug group of the render pass is still open";

	/* No query is left open. */
	if (pass->querying != 0U)
		return "end: an occlusion query is still open";

	/* The draws are within maxDrawCount. */
	if (pass->drawer.draws > pass->most_draws)
		return "end: there are more draws than maxDrawCount";

	/* The pass can end. */
	return NULL;
}
