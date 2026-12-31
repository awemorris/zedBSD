/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The render bundles of WebGPU's device layer: createRenderBundleEncoder, its
 * finish and executeBundles.  The bundle encoder's drawing commands are those
 * of a render pass (draw.c).
 *
 * A finished bundle keeps its own list of steps, with its holds, and the
 * usage scope of everything it names; executeBundles records one step that
 * names the bundle, held through the pass's list, and adds the bundle's scope
 * and draws to the pass's.
 */

#include "webgpu/draw.h"

#include "webgpu/device.h"
#include "webgpu/format.h"
#include "webgpu/render-pass.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int webgpu_bundle_layout(const struct webgpu_device *device, const struct webgpu_bundle_descriptor *descriptor, struct webgpu_target_layout *targets, char *text, size_t room);
static const char *webgpu_bundle_refusal(const struct webgpu_bundle_encoder *encoder);
static int webgpu_bundle_fits(struct webgpu_render_pass *pass, const struct webgpu_bundle *bundle);
static void webgpu_bundle_execute(struct webgpu_render_pass *pass, struct webgpu_bundle *bundle);

/*
 * createRenderBundleEncoder: makes the encoder of a handle the page made.  A
 * bad layout raises a validation error and gives an invalid encoder; a lost
 * device gives an invalid one and raises nothing.
 */
void
webgpu_bundle_encoder_create(
	struct webgpu_device *device,
	struct webgpu_bundle_encoder *encoder,
	const struct webgpu_bundle_descriptor *descriptor,
	const char *label)
{
	char name[WEBGPU_NAME_ROOM];
	char text[WEBGPU_ERROR_ROOM];
	int error;

	/* The handle the page made is of a render bundle encoder. */
	assert(encoder->recorder.object.kind == WEBGPU_KIND_BUNDLE_ENCODER);

	/* The encoder holds its device and has its number; it starts open with nothing set. */
	webgpu_object_begin(&encoder->recorder.object, device, label);
	encoder->recorder.state = WEBGPU_RECORDER_OPEN;
	webgpu_steps_init(&encoder->steps, encoder->recorder.object.id);
	webgpu_drawer_init(&encoder->drawer, &encoder->recorder, &encoder->steps, &encoder->targets);

	/* A lost device makes only invalid objects. */
	if (device->lost != 0) {
		encoder->recorder.object.invalid = 1;
		return;
	}

	/* The rules of the layout. */
	error = webgpu_bundle_layout(device, descriptor, &encoder->targets, text, sizeof(text));
	if (error != 0) {
		encoder->recorder.object.invalid = 1;
		webgpu_object_name(&encoder->recorder.object, name, sizeof(name));
		webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s: createRenderBundleEncoder: %s", name, text);
		return;
	}

	/* The read-only aspects and the scope of the bundle. */
	encoder->drawer.depth_read_only = descriptor->depth_read_only;
	encoder->drawer.stencil_read_only = descriptor->stencil_read_only;
	error = webgpu_scope_create(&encoder->drawer.scope);
	if (error != 0) {
		encoder->recorder.object.invalid = 1;
		webgpu_report_failure(device, ENOMEM, "out of memory");
	}
}

/*
 * finish: ends the bundle encoder and makes the bundle of a handle the page
 * made.  An encoder that is broken, not open, or whose scope or debug groups
 * are wrong raises one validation error and gives an invalid bundle.
 */
void
webgpu_bundle_finish(
	struct webgpu_bundle_encoder *encoder,
	struct webgpu_bundle *bundle,
	const char *label)
{
	struct webgpu_device *device;
	const char *refusal;
	char name[WEBGPU_NAME_ROOM];

	/* The handle the page made is of a render bundle. */
	assert(bundle->object.kind == WEBGPU_KIND_BUNDLE);

	/* The bundle is an object of the encoder's device, even when it is refused. */
	device = encoder->recorder.object.device;
	webgpu_object_begin(&bundle->object, device, label);

	/* What the rules of finish see is the encoder as it was before it ends. */
	refusal = webgpu_bundle_refusal(encoder);
	encoder->recorder.state = WEBGPU_RECORDER_ENDED;
	if (refusal != NULL) {
		bundle->object.invalid = 1;
		webgpu_object_name(&encoder->recorder.object, name, sizeof(name));
		webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s: %s", name, refusal);
		return;
	}

	/* The list, its holds and the scope are the bundle's now; the encoder keeps an empty list. */
	bundle->steps = encoder->steps;
	webgpu_steps_init(&encoder->steps, encoder->recorder.object.id);
	bundle->scope = encoder->drawer.scope;
	encoder->drawer.scope = NULL;

	/* What a pass must have to execute it, and what it adds. */
	bundle->targets = encoder->targets;
	bundle->depth_read_only = encoder->drawer.depth_read_only;
	bundle->stencil_read_only = encoder->drawer.stencil_read_only;
	bundle->draws = encoder->drawer.draws;
}

/*
 * executeBundles: runs bundles in a pass whose targets are theirs, after which
 * the pass has nothing set, even with no bundle.
 */
void
webgpu_render_pass_execute_bundles(
	struct webgpu_render_pass *pass,
	struct webgpu_bundle *const *bundles,
	uint32_t count)
{
	uint32_t index;
	int open;
	int fits;

	/* The state of the pass decides first. */
	open = webgpu_recorder_open(&pass->recorder);
	if (open == 0)
		return;

	/* Every bundle is checked before any is recorded. */
	for (index = 0; index < count; index++) {
		fits = webgpu_bundle_fits(pass, bundles[index]);
		if (fits == 0)
			return;
	}

	/* Each in turn. */
	for (index = 0; index < count && pass->recorder.object.invalid == 0; index++)
		webgpu_bundle_execute(pass, bundles[index]);

	/* Nothing is set any more. */
	webgpu_drawer_clear(&pass->drawer);
}

/*
 * Releases what a bundle encoder owns at its last hold.
 */
void
webgpu_bundle_encoder_free(
	struct webgpu_object *object)
{
	struct webgpu_bundle_encoder *encoder;

	/* The object is the first member of the recorder, which is the first of the encoder. */
	encoder = (struct webgpu_bundle_encoder *)object;

	/* The mistake, and the list and the scope finish did not take. */
	free(encoder->recorder.mistake);
	webgpu_steps_release(&encoder->steps);
	webgpu_scope_free(encoder->drawer.scope);
}

/*
 * Releases what a bundle owns at its last hold.
 */
void
webgpu_bundle_free(
	struct webgpu_object *object)
{
	struct webgpu_bundle *bundle;

	/* The object is the first member of the bundle. */
	bundle = (struct webgpu_bundle *)object;

	/* The list with its holds, and the scope. */
	webgpu_steps_release(&bundle->steps);
	webgpu_scope_free(bundle->scope);
}

/*
 * The rules of createRenderBundleEncoder: color formats that can be drawn
 * into within the limits, a depth-or-stencil format, and at least one of
 * them.  0 with the layout in targets, or EINVAL with what is wrong in text.
 */
static int
webgpu_bundle_layout(
	const struct webgpu_device *device,
	const struct webgpu_bundle_descriptor *descriptor,
	struct webgpu_target_layout *targets,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	uint64_t bytes;
	uint32_t abilities;
	uint32_t format;
	uint32_t index;
	int allowed;

	/* The number of color formats. */
	if (descriptor->format_count > device->limits.max_color_attachments || descriptor->format_count > WEBGPU_COLOR_TARGETS_MOST) {
		snprintf(text, room, "there are more color formats than maxColorAttachments");
		return EINVAL;
	}

	/* Each color format that is not null, and its cost in bytes. */
	bytes = 0;
	memset(targets, 0, sizeof(*targets));
	for (index = 0; index < descriptor->format_count; index++) {
		format = descriptor->formats[index];
		if (format == WEBGPU_FORMAT_NONE)
			continue;

		/* A color format of the device that can be drawn into. */
		allowed = webgpu_format_allowed((enum webgpu_format)format, device->features);
		info = webgpu_format_info((enum webgpu_format)format);
		abilities = webgpu_format_abilities((enum webgpu_format)format, device->features);
		if (allowed == 0 || info->aspects != WEBGPU_ASPECT_COLOR || (abilities & WEBGPU_CAN_RENDER) == 0U) {
			snprintf(text, room, "color format %u cannot be drawn into", (unsigned int)index);
			return EINVAL;
		}

		/* Its bytes, and its place, which the last one that is not null sets. */
		bytes = webgpu_target_cost(bytes, format);
		targets->formats[index] = format;
		targets->count = index + 1U;
	}

	/* The bytes a sample of all of them takes. */
	if (bytes > device->limits.max_color_attachment_bytes_per_sample) {
		snprintf(text, room, "the color formats take more than maxColorAttachmentBytesPerSample");
		return EINVAL;
	}

	/* The depth and stencil format. */
	if (descriptor->depth != WEBGPU_FORMAT_NONE) {
		allowed = webgpu_format_allowed((enum webgpu_format)descriptor->depth, device->features);
		info = webgpu_format_info((enum webgpu_format)descriptor->depth);
		if (allowed == 0 || (info->aspects & (WEBGPU_ASPECT_DEPTH | WEBGPU_ASPECT_STENCIL)) == 0U) {
			snprintf(text, room, "depthStencilFormat is not a depth or stencil format");
			return EINVAL;
		}
	}

	/* There is something to draw into. */
	if (targets->count == 0 && descriptor->depth == WEBGPU_FORMAT_NONE) {
		snprintf(text, room, "there is no attachment");
		return EINVAL;
	}

	/* Succeeded: the layout is complete. */
	targets->depth = descriptor->depth;
	targets->samples = descriptor->samples;
	return 0;
}

/* Tells why finish is refused; NULL when it is not. */
static const char *
webgpu_bundle_refusal(
	const struct webgpu_bundle_encoder *encoder)
{
	int failed;

	/* A broken encoder says what broke it. */
	if (encoder->recorder.object.invalid != 0) {
		if (encoder->recorder.mistake != NULL)
			return encoder->recorder.mistake;

		/* Without a sentence, this one. */
		return "finish: the render bundle encoder is invalid";
	}

	/* Only an open encoder can end. */
	if (encoder->recorder.state != WEBGPU_RECORDER_OPEN)
		return "finish: the render bundle encoder has ended already";

	/* The uses of the whole bundle can be together. */
	failed = webgpu_scope_failed(encoder->drawer.scope);
	if (failed != 0)
		return "finish: a resource is used in two ways in the render bundle";

	/* Every debug group is closed. */
	if (encoder->recorder.groups != 0)
		return "finish: a debug group of the render bundle is still open";

	/* The bundle can be finished. */
	return NULL;
}

/* Tells whether a pass can execute a bundle, breaking the pass when it cannot. */
static int
webgpu_bundle_fits(
	struct webgpu_render_pass *pass,
	const struct webgpu_bundle *bundle)
{
	int usable;
	int equal;

	/* A good bundle of this device. */
	usable = webgpu_object_usable(&bundle->object, pass->recorder.object.device);
	if (usable == 0) {
		webgpu_recorder_fail(&pass->recorder, "executeBundles: a bundle is invalid or of another device");
		return 0;
	}

	/* Made for the pass's formats and sample count. */
	equal = webgpu_target_layout_equal(&bundle->targets, &pass->targets);
	if (equal == 0) {
		webgpu_recorder_fail(&pass->recorder, "executeBundles: a bundle's formats and sample count are not those of the pass");
		return 0;
	}

	/* A read-only aspect of the pass is read-only in the bundle too. */
	if (pass->drawer.depth_read_only != 0U && bundle->depth_read_only == 0U) {
		webgpu_recorder_fail(&pass->recorder, "executeBundles: the pass's depth is read-only and a bundle's is not");
		return 0;
	}

	/* And the stencil. */
	if (pass->drawer.stencil_read_only != 0U && bundle->stencil_read_only == 0U) {
		webgpu_recorder_fail(&pass->recorder, "executeBundles: the pass's stencil is read-only and a bundle's is not");
		return 0;
	}

	/* It can. */
	return 1;
}

/* Adds one bundle to the pass: its draws, its uses, its hold and its step. */
static void
webgpu_bundle_execute(
	struct webgpu_render_pass *pass,
	struct webgpu_bundle *bundle)
{
	struct webgpu_conflict conflict;
	struct webgpu_step step;
	int error;

	/* Its draws count in the pass's. */
	pass->drawer.draws += bundle->draws;

	/* What it uses is used by the pass; a conflict marks the scope, which end reports. */
	error = webgpu_scope_join(pass->drawer.scope, bundle->scope, &conflict);
	if (error == ENOMEM) {
		webgpu_recorder_fail(&pass->recorder, "executeBundles: out of memory");
		return;
	}

	/* The list keeps the bundle, and the bundle keeps what it names. */
	error = webgpu_steps_use(pass->drawer.steps, &bundle->object);
	if (error != 0) {
		webgpu_recorder_fail(&pass->recorder, "executeBundles: out of memory");
		return;
	}

	/* The step that runs it. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_EXECUTE_BUNDLE;
	step.u.bundle = bundle;
	error = webgpu_steps_add(pass->drawer.steps, &step);
	if (error != 0)
		webgpu_recorder_fail(&pass->recorder, "executeBundles: out of memory");
}
