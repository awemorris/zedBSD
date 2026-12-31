/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of a command encoder that write a buffer from the GPU:
 * copyBufferToBuffer and clearBuffer.
 *
 * A command of nothing is checked like any other and then not recorded.
 */

#include "webgpu/encoder.h"

#include <string.h>

static const char *webgpu_copy_refusal(const struct webgpu_device *device, const struct webgpu_step *step);
static const char *webgpu_clear_refusal(const struct webgpu_device *device, const struct webgpu_step *step);
static int webgpu_copy_outside(const struct webgpu_buffer *buffer, uint64_t offset, uint64_t size);

/*
 * Records copyBufferToBuffer.  A size left out is the rest of the source.
 */
void
webgpu_encoder_copy_buffer(
	struct webgpu_encoder *encoder,
	struct webgpu_buffer *source,
	uint64_t source_offset,
	struct webgpu_buffer *target,
	uint64_t target_offset,
	uint64_t size,
	int has_size)
{
	struct webgpu_step step;
	const char *refusal;
	int open;
	int error;

	/* The state of the encoder decides first. */
	open = webgpu_recorder_open(&encoder->recorder);
	if (open == 0)
		return;

	/* The rest of the source; past its end there is none, and the check of the range refuses. */
	if (has_size == 0) {
		size = 0;
		if (source_offset <= source->size)
			size = source->size - source_offset;
	}

	/* The command as it will be recorded. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_COPY_BUFFER;
	step.u.copy.source = source;
	step.u.copy.target = target;
	step.u.copy.source_offset = source_offset;
	step.u.copy.target_offset = target_offset;
	step.u.copy.size = size;

	/* The rules of copyBufferToBuffer. */
	refusal = webgpu_copy_refusal(encoder->recorder.object.device, &step);
	if (refusal != NULL) {
		webgpu_recorder_fail(&encoder->recorder, "copyBufferToBuffer: %s", refusal);
		return;
	}

	/* A copy of nothing does nothing. */
	if (size == 0)
		return;

	/* The list holds both buffers and takes the command. */
	error = webgpu_steps_use(&encoder->steps, &source->object);
	if (error == 0)
		error = webgpu_steps_use(&encoder->steps, &target->object);
	if (error == 0)
		error = webgpu_steps_add(&encoder->steps, &step);
	if (error != 0)
		webgpu_recorder_fail(&encoder->recorder, "copyBufferToBuffer: out of memory");
}

/*
 * Records clearBuffer.  A size left out is the rest of the buffer.
 */
void
webgpu_encoder_clear_buffer(
	struct webgpu_encoder *encoder,
	struct webgpu_buffer *target,
	uint64_t offset,
	uint64_t size,
	int has_size)
{
	struct webgpu_step step;
	const char *refusal;
	int open;
	int error;

	/* The state of the encoder decides first. */
	open = webgpu_recorder_open(&encoder->recorder);
	if (open == 0)
		return;

	/* The rest of the buffer; past its end there is none, and the check of the range refuses. */
	if (has_size == 0) {
		size = 0;
		if (offset <= target->size)
			size = target->size - offset;
	}

	/* The command as it will be recorded. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_CLEAR_BUFFER;
	step.u.clear.target = target;
	step.u.clear.offset = offset;
	step.u.clear.size = size;

	/* The rules of clearBuffer. */
	refusal = webgpu_clear_refusal(encoder->recorder.object.device, &step);
	if (refusal != NULL) {
		webgpu_recorder_fail(&encoder->recorder, "clearBuffer: %s", refusal);
		return;
	}

	/* A clear of nothing does nothing. */
	if (size == 0)
		return;

	/* The list holds the buffer and takes the command. */
	error = webgpu_steps_use(&encoder->steps, &target->object);
	if (error == 0)
		error = webgpu_steps_add(&encoder->steps, &step);
	if (error != 0)
		webgpu_recorder_fail(&encoder->recorder, "clearBuffer: out of memory");
}

/* Tells why a copy between buffers is refused; NULL when it is not. */
static const char *
webgpu_copy_refusal(
	const struct webgpu_device *device,
	const struct webgpu_step *step)
{
	const struct webgpu_buffer *source;
	const struct webgpu_buffer *target;
	int usable;
	int outside;

	source = step->u.copy.source;
	target = step->u.copy.target;

	/* Both are valid buffers of the encoder's device. */
	usable = webgpu_object_usable(&source->object, device);
	if (usable == 0)
		return "the source cannot be used with this encoder";

	usable = webgpu_object_usable(&target->object, device);
	if (usable == 0)
		return "the destination cannot be used with this encoder";

	/* Each was made for its side of a copy. */
	if ((source->usage & WEBGPU_BUFFER_COPY_SRC) == 0)
		return "the source has no COPY_SRC usage";
	if ((target->usage & WEBGPU_BUFFER_COPY_DST) == 0)
		return "the destination has no COPY_DST usage";

	/* The alignment of a copy. */
	if ((step->u.copy.size % 4U) != 0)
		return "size is not a multiple of 4";
	if ((step->u.copy.source_offset % 4U) != 0)
		return "sourceOffset is not a multiple of 4";
	if ((step->u.copy.target_offset % 4U) != 0)
		return "destinationOffset is not a multiple of 4";

	/* The ranges are inside the buffers. */
	outside = webgpu_copy_outside(source, step->u.copy.source_offset, step->u.copy.size);
	if (outside != 0)
		return "the range is outside the source";

	outside = webgpu_copy_outside(target, step->u.copy.target_offset, step->u.copy.size);
	if (outside != 0)
		return "the range is outside the destination";

	/* A buffer cannot be copied into itself. */
	if (source == target)
		return "the source and the destination are the same buffer";

	/* The copy can be recorded. */
	return NULL;
}

/* Tells why a clearBuffer is refused; NULL when it is not. */
static const char *
webgpu_clear_refusal(
	const struct webgpu_device *device,
	const struct webgpu_step *step)
{
	const struct webgpu_buffer *target;
	int usable;
	int outside;

	target = step->u.clear.target;

	/* A valid buffer of the encoder's device. */
	usable = webgpu_object_usable(&target->object, device);
	if (usable == 0)
		return "the buffer cannot be used with this encoder";

	/* Made to be written into. */
	if ((target->usage & WEBGPU_BUFFER_COPY_DST) == 0)
		return "the buffer has no COPY_DST usage";

	/* The alignment of a fill. */
	if ((step->u.clear.size % 4U) != 0)
		return "size is not a multiple of 4";
	if ((step->u.clear.offset % 4U) != 0)
		return "offset is not a multiple of 4";

	/* The range is inside the buffer. */
	outside = webgpu_copy_outside(target, step->u.clear.offset, step->u.clear.size);
	if (outside != 0)
		return "the range is outside the buffer";

	/* The clear can be recorded. */
	return NULL;
}

/* Tells whether a range goes past the end of a buffer; no addition can overflow. */
static int
webgpu_copy_outside(
	const struct webgpu_buffer *buffer,
	uint64_t offset,
	uint64_t size)
{
	/* The start is past the end. */
	if (offset > buffer->size)
		return 1;

	/* The rest of the buffer is too short. */
	if (size > buffer->size - offset)
		return 1;

	/* The range is inside. */
	return 0;
}
