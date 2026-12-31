/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The compute pass of WebGPU's device layer: beginComputePass, setPipeline,
 * dispatchWorkgroups, dispatchWorkgroupsIndirect and end.
 *
 * Each dispatch is checked here and recorded with what it needs: the
 * pipeline, the groups its layout uses with their dynamic offsets, and the
 * counts.  A pass that breaks a rule keeps the first sentence of what was
 * wrong, which end hands to the encoder.
 */

#include "webgpu/binder.h"

#include "webgpu/buffer.h"
#include "webgpu/device.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the three counts of an indirect dispatch. */
#define COMPUTE_INDIRECT_SIZE	12U

static int webgpu_compute_pass_ready(struct webgpu_compute_pass *pass, struct webgpu_buffer *indirect, const char *command);
static int webgpu_compute_pass_scope(struct webgpu_compute_pass *pass, struct webgpu_buffer *indirect, const char *command);
static void webgpu_compute_pass_record(struct webgpu_compute_pass *pass, struct webgpu_step *step, const char *command);

/*
 * beginComputePass: makes the pass of a handle the page made and locks its
 * encoder.  timestamps says the page gave timestampWrites, which needs a
 * feature no device of this browser has.
 */
void
webgpu_compute_pass_begin(
	struct webgpu_encoder *encoder,
	struct webgpu_compute_pass *pass,
	const char *label,
	int timestamps)
{
	struct webgpu_device *device;
	enum webgpu_recorder_state state;
	int open;

	assert(pass->recorder.object.kind == WEBGPU_KIND_COMPUTE_PASS);

	/* The pass holds its device and has its number; it starts open and holds its encoder. */
	device = encoder->recorder.object.device;
	webgpu_object_begin(&pass->recorder.object, device, label);
	pass->recorder.state = WEBGPU_RECORDER_OPEN;
	webgpu_object_hold(&encoder->recorder.object);
	pass->encoder = encoder;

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

	if (timestamps != 0)
		webgpu_recorder_fail(&pass->recorder, "beginComputePass: timestampWrites needs the timestamp-query feature, which is not enabled");
}

/*
 * setPipeline: the pipeline the next dispatches run.
 */
void
webgpu_compute_pass_set_pipeline(
	struct webgpu_compute_pass *pass,
	struct webgpu_compute_pipeline *pipeline)
{
	int open;
	int usable;
	int error;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* The pipeline must be a good one of this device. */
	usable = webgpu_object_usable(&pipeline->object, pass->recorder.object.device);
	if (usable == 0) {
		webgpu_recorder_fail(&pass->recorder, "setPipeline: the pipeline is invalid or of another device");
		return;
	}

	/* The list keeps it for as long as the commands that run it. */
	error = webgpu_steps_use(&pass->encoder->steps, &pipeline->object);
	if (error != 0) {
		webgpu_recorder_fail(&pass->recorder, "setPipeline: out of memory");
		return;
	}

	pass->pipeline = pipeline;
}

/*
 * dispatchWorkgroups: checks and records a grid of x by y by z workgroups.
 */
void
webgpu_compute_pass_dispatch(
	struct webgpu_compute_pass *pass,
	uint32_t x,
	uint32_t y,
	uint32_t z)
{
	struct webgpu_step step;
	uint32_t most;
	int open;
	int error;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* The pipeline, its groups and what they use. */
	error = webgpu_compute_pass_ready(pass, NULL, "dispatchWorkgroups");
	if (error != 0)
		return;

	most = pass->recorder.object.device->limits.max_compute_workgroups_per_dimension;
	if (x > most || y > most || z > most) {
		webgpu_recorder_fail(&pass->recorder, "dispatchWorkgroups: a count is above maxComputeWorkgroupsPerDimension");
		return;
	}

	/* A grid with no workgroup runs nothing. */
	if (x == 0 || y == 0 || z == 0)
		return;

	memset(&step, 0, sizeof(step));
	step.u.dispatch.count[0] = x;
	step.u.dispatch.count[1] = y;
	step.u.dispatch.count[2] = z;
	webgpu_compute_pass_record(pass, &step, "dispatchWorkgroups");
}

/*
 * dispatchWorkgroupsIndirect: checks and records a grid whose counts the GPU
 * reads from a buffer at offset.
 */
void
webgpu_compute_pass_dispatch_indirect(
	struct webgpu_compute_pass *pass,
	struct webgpu_buffer *indirect,
	uint64_t offset)
{
	struct webgpu_step step;
	int open;
	int usable;
	int error;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* The buffer must be a good one with room for the three counts; a destroyed one is refused at submit. */
	usable = webgpu_object_usable(&indirect->object, pass->recorder.object.device);
	if (usable == 0) {
		webgpu_recorder_fail(&pass->recorder, "dispatchWorkgroupsIndirect: the buffer is invalid or of another device");
		return;
	}

	if ((indirect->usage & WEBGPU_BUFFER_INDIRECT) == 0U) {
		webgpu_recorder_fail(&pass->recorder, "dispatchWorkgroupsIndirect: the buffer has no INDIRECT usage");
		return;
	}

	if (indirect->size < COMPUTE_INDIRECT_SIZE || offset > indirect->size - COMPUTE_INDIRECT_SIZE) {
		webgpu_recorder_fail(&pass->recorder, "dispatchWorkgroupsIndirect: the counts end past the buffer");
		return;
	}

	if (offset % 4U != 0U) {
		webgpu_recorder_fail(&pass->recorder, "dispatchWorkgroupsIndirect: the offset is not a multiple of 4");
		return;
	}

	/* The pipeline, its groups and what they use, with the buffer read as the counts. */
	error = webgpu_compute_pass_ready(pass, indirect, "dispatchWorkgroupsIndirect");
	if (error != 0)
		return;

	error = webgpu_steps_use(&pass->encoder->steps, &indirect->object);
	if (error != 0) {
		webgpu_recorder_fail(&pass->recorder, "dispatchWorkgroupsIndirect: out of memory");
		return;
	}

	memset(&step, 0, sizeof(step));
	step.u.dispatch.indirect = indirect;
	step.u.dispatch.offset = offset;
	webgpu_compute_pass_record(pass, &step, "dispatchWorkgroupsIndirect");
}

/*
 * end: unlocks the encoder.  A pass that is broken, or has a debug group open,
 * breaks the encoder; a pass that is not the one locking its encoder raises a
 * validation error.
 */
void
webgpu_compute_pass_end(
	struct webgpu_compute_pass *pass)
{
	struct webgpu_encoder *encoder;
	const char *mistake;
	char name[WEBGPU_NAME_ROOM];

	/* The pass must be open and its encoder locked. */
	encoder = pass->encoder;
	if (pass->recorder.state != WEBGPU_RECORDER_OPEN || encoder->recorder.state != WEBGPU_RECORDER_LOCKED) {
		webgpu_object_name(&pass->recorder.object, name, sizeof(name));
		webgpu_report(pass->recorder.object.device, WEBGPU_ERROR_VALIDATION, "%s: end: the pass is not open", name);
		return;
	}

	pass->recorder.state = WEBGPU_RECORDER_ENDED;
	encoder->recorder.state = WEBGPU_RECORDER_OPEN;

	/* What was wrong with the pass is the encoder's from now on. */
	if (pass->recorder.object.invalid != 0) {
		mistake = "the compute pass is invalid";
		if (pass->recorder.mistake != NULL)
			mistake = pass->recorder.mistake;

		webgpu_recorder_fail(&encoder->recorder, "%s", mistake);
		return;
	}

	if (pass->recorder.groups != 0)
		webgpu_recorder_fail(&encoder->recorder, "end: a debug group of the compute pass is still open");
}

/*
 * Releases what a compute pass owns at its last hold.
 */
void
webgpu_compute_pass_free(
	struct webgpu_object *object)
{
	struct webgpu_compute_pass *pass;

	/* The object is the first member of the recorder, which is the first of the pass. */
	pass = (struct webgpu_compute_pass *)object;

	/* The mistake, the scope and the hold of the encoder; a pass never begun has none. */
	free(pass->recorder.mistake);
	webgpu_scope_free(pass->scope);
	if (pass->encoder != NULL)
		webgpu_object_release(&pass->encoder->recorder.object);
}

/*
 * The rules common to both dispatches: a pipeline, groups that fit it, and one
 * usage scope for what they and the indirect buffer use.  0, or an error after
 * which the pass is broken.
 */
static int
webgpu_compute_pass_ready(
	struct webgpu_compute_pass *pass,
	struct webgpu_buffer *indirect,
	const char *command)
{
	struct webgpu_compute_pipeline *pipeline;
	int checked;
	int error;

	/* There is nothing to run without a pipeline. */
	pipeline = pass->pipeline;
	if (pipeline == NULL) {
		webgpu_recorder_fail(&pass->recorder, "%s: no pipeline is set", command);
		return EINVAL;
	}

	/* Whether these groups passed with this pipeline already, scope and all. */
	checked = pass->binder.checked == pipeline->object.id;

	error = webgpu_binder_check(&pass->binder, &pass->recorder, &pass->encoder->steps, pipeline->layout, pipeline->requirements, pipeline->requirement_count, pipeline->object.id);
	if (error != 0)
		return error;

	/* The scope depends only on the groups and the pipeline, unless a buffer is added. */
	if (checked != 0 && indirect == NULL)
		return 0;

	error = webgpu_compute_pass_scope(pass, indirect, command);
	if (error != 0)
		return error;

	/* Succeeded: the dispatch may run. */
	return 0;
}

/* Puts what the pipeline's groups and the indirect buffer use in one scope, which must allow all of it. */
static int
webgpu_compute_pass_scope(
	struct webgpu_compute_pass *pass,
	struct webgpu_buffer *indirect,
	const char *command)
{
	const struct webgpu_pipeline_layout *layout;
	struct webgpu_conflict conflict;
	struct webgpu_range range;
	uint32_t index;
	int error;

	/* One scope serves every dispatch of the pass. */
	error = 0;
	if (pass->scope == NULL)
		error = webgpu_scope_create(&pass->scope);
	else
		webgpu_scope_clear(pass->scope);

	/* Every binding of the groups the pipeline's layout uses, whatever stage sees it. */
	layout = pass->pipeline->layout;
	for (index = 0; index < layout->count && error == 0; index++) {
		if (layout->groups[index] != NULL)
			error = webgpu_group_uses(pass->binder.groups[index], pass->scope, &conflict);
	}

	/* The indirect buffer is read by the GPU for the counts. */
	if (error == 0 && indirect != NULL) {
		memset(&range, 0, sizeof(range));
		range.levels = 1;
		range.layers = 1;
		range.aspects = 1;
		error = webgpu_scope_add(pass->scope, indirect, &indirect->track.shape, &range, WEBGPU_USE_INDIRECT, &conflict);
	}

	if (error == ENOMEM) {
		webgpu_recorder_fail(&pass->recorder, "%s: out of memory", command);
		return error;
	}

	if (error != 0) {
		webgpu_recorder_fail(&pass->recorder, "%s: a resource cannot be used both as %s and as %s in one dispatch", command, webgpu_use_name(conflict.before), webgpu_use_name(conflict.added));
		return error;
	}

	/* Succeeded: the uses can be together. */
	return 0;
}

/* Fills in the pipeline and the groups of a dispatch and appends it. */
static void
webgpu_compute_pass_record(
	struct webgpu_compute_pass *pass,
	struct webgpu_step *step,
	const char *command)
{
	const struct webgpu_pipeline_layout *layout;
	uint32_t index;
	int error;

	step->kind = WEBGPU_STEP_DISPATCH;
	step->u.dispatch.pipeline = pass->pipeline;

	/* Only the groups the pipeline uses; the others stay NULL. */
	layout = pass->pipeline->layout;
	for (index = 0; index < layout->count; index++) {
		if (layout->groups[index] == NULL)
			continue;

		step->u.dispatch.groups[index] = pass->binder.groups[index];
		step->u.dispatch.offsets[index] = pass->binder.offsets[index];
	}

	error = webgpu_steps_add(&pass->encoder->steps, step);
	if (error != 0)
		webgpu_recorder_fail(&pass->recorder, "%s: out of memory", command);
}
