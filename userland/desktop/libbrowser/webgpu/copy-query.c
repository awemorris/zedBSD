/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * resolveQuerySet: the values of the queries go into a buffer, eight bytes for
 * each.  A resolve of no query is checked and not recorded.
 */

#include "webgpu/copy.h"

#include "webgpu/buffer.h"
#include "webgpu/encoder.h"
#include "webgpu/sampler.h"

#include <string.h>

/* The bytes of one query's value, and what the offset of the destination steps by. */
#define WEBGPU_QUERY_BYTES		8U
#define WEBGPU_QUERY_OFFSET_STEP	256U

static const char *webgpu_resolve_refusal(const struct webgpu_device *device, const struct webgpu_step *step);

/*
 * Records resolveQuerySet.
 */
void
webgpu_encoder_resolve_queries(
	struct webgpu_encoder *encoder,
	struct webgpu_query_set *query_set,
	uint32_t first,
	uint32_t count,
	struct webgpu_buffer *target,
	uint64_t offset)
{
	struct webgpu_step step;
	const char *refusal;
	int open;
	int error;

	/* The state of the encoder decides first. */
	open = webgpu_recorder_open(&encoder->recorder);
	if (open == 0)
		return;

	/* The command as it will be recorded. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_RESOLVE_QUERIES;
	step.u.resolve.query_set = query_set;
	step.u.resolve.first = first;
	step.u.resolve.count = count;
	step.u.resolve.target = target;
	step.u.resolve.offset = offset;

	/* The rules of resolveQuerySet. */
	refusal = webgpu_resolve_refusal(encoder->recorder.object.device, &step);
	if (refusal != NULL) {
		webgpu_recorder_fail(&encoder->recorder, "resolveQuerySet: %s", refusal);
		return;
	}

	/* No query leaves nothing to write. */
	if (count == 0)
		return;

	/* The list holds the query set and the buffer and takes the command. */
	error = webgpu_steps_use(&encoder->steps, &query_set->object);
	if (error == 0)
		error = webgpu_steps_use(&encoder->steps, &target->object);
	if (error == 0)
		error = webgpu_steps_add(&encoder->steps, &step);
	if (error != 0)
		webgpu_recorder_fail(&encoder->recorder, "resolveQuerySet: out of memory");
}

/* Tells why a resolve is refused; NULL when it is not. */
static const char *
webgpu_resolve_refusal(
	const struct webgpu_device *device,
	const struct webgpu_step *step)
{
	const struct webgpu_query_set *query_set;
	const struct webgpu_buffer *target;
	uint64_t bytes;
	int usable;

	/* The two objects of the command. */
	query_set = step->u.resolve.query_set;
	target = step->u.resolve.target;

	/* Both are valid objects of the encoder's device. */
	usable = webgpu_object_usable(&query_set->object, device);
	if (usable == 0)
		return "the query set cannot be used with this encoder";

	usable = webgpu_object_usable(&target->object, device);
	if (usable == 0)
		return "the destination cannot be used with this encoder";

	/* A buffer made to take query values. */
	if ((target->usage & WEBGPU_BUFFER_QUERY_RESOLVE) == 0)
		return "the destination has no QUERY_RESOLVE usage";

	/* The queries are of the set; their end is counted in 64 bits. */
	if (step->u.resolve.first >= query_set->count)
		return "firstQuery is not below the number of queries";
	if ((uint64_t)step->u.resolve.first + step->u.resolve.count > query_set->count)
		return "the queries are past the end of the query set";

	/* The destination is aligned and holds them. */
	if ((step->u.resolve.offset % WEBGPU_QUERY_OFFSET_STEP) != 0)
		return "destinationOffset is not a multiple of 256";

	bytes = (uint64_t)step->u.resolve.count * WEBGPU_QUERY_BYTES;
	if (step->u.resolve.offset > target->size || bytes > target->size - step->u.resolve.offset)
		return "the values are outside the destination";

	/* The resolve can be recorded. */
	return NULL;
}
