/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The samplers and query sets of WebGPU's device timeline: the rules of
 * createSampler and createQuerySet.
 */

#include "webgpu/sampler.h"

#include "webgpu/backend.h"
#include "webgpu/session.h"

#include <assert.h>
#include <stddef.h>

static const char *webgpu_sampler_refusal(const struct webgpu_sampler_values *values);
static void webgpu_sampler_marks(struct webgpu_sampler *sampler);
static void webgpu_sampler_make(struct webgpu_device *device, struct webgpu_object *object, const char *failure);
static void webgpu_sampler_report(struct webgpu_device *device, const struct webgpu_object *object, const char *refusal);

/*
 * Makes the sampler of a handle the page made.
 */
void
webgpu_sampler_create(
	struct webgpu_device *device,
	struct webgpu_sampler *sampler,
	const struct webgpu_sampler_descriptor *descriptor)
{
	const char *refusal;

	assert(sampler->object.kind == WEBGPU_KIND_SAMPLER);

	/* The sampler holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&sampler->object, device, descriptor->label);

	/* Its values, and what they make of it. */
	sampler->values = descriptor->values;
	webgpu_sampler_marks(sampler);

	/* A lost device makes only invalid objects, and raises nothing. */
	if (device->lost != 0) {
		sampler->object.invalid = 1;
		return;
	}

	/* The rules of createSampler. */
	refusal = webgpu_sampler_refusal(&descriptor->values);
	if (refusal != NULL) {
		sampler->object.invalid = 1;
		webgpu_sampler_report(device, &sampler->object, refusal);
		return;
	}

	/* What the GPU needs to sample with it. */
	webgpu_sampler_make(device, &sampler->object, "the sampler cannot be made");
}

/*
 * Makes the query set of a handle the page made.
 */
void
webgpu_query_set_create(
	struct webgpu_device *device,
	struct webgpu_query_set *query_set,
	const struct webgpu_query_set_descriptor *descriptor)
{
	assert(query_set->object.kind == WEBGPU_KIND_QUERY_SET);

	/* The query set holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&query_set->object, device, descriptor->label);
	query_set->type = descriptor->type;
	query_set->count = descriptor->count;

	/* A lost device makes only invalid objects, and raises nothing. */
	if (device->lost != 0) {
		query_set->object.invalid = 1;
		return;
	}

	/* No feature that would let time be queried is offered. */
	if (descriptor->type != WEBGPU_QUERY_OCCLUSION) {
		query_set->object.invalid = 1;
		webgpu_sampler_report(device, &query_set->object, "only occlusion queries are offered");
		return;
	}

	/* A set holds only so many queries. */
	if (descriptor->count > WEBGPU_QUERIES_MOST) {
		query_set->object.invalid = 1;
		webgpu_sampler_report(device, &query_set->object, "count is larger than 4096");
		return;
	}

	/* The counters on the GPU, all zero. */
	webgpu_sampler_make(device, &query_set->object, "the query set cannot be made");
}

/*
 * Destroys a query set: its GPU memory goes and it can never be used again.
 * It may be called any number of times.
 */
void
webgpu_query_set_destroy(
	struct webgpu_query_set *query_set)
{
	struct webgpu_session *session;

	/* The query set is over; a submit that uses it is refused from now on. */
	session = query_set->object.device->session;
	query_set->object.destroyed = 1;

	/* Frees what the backend made for it; a second call finds nothing. */
	session->backend->release(session->native, &query_set->object);
}

/* Tells why a createSampler is refused; NULL when it is not.  A comparison with a NaN is false, so a NaN is refused. */
static const char *
webgpu_sampler_refusal(
	const struct webgpu_sampler_values *values)
{
	/* The levels of detail form a range from zero up. */
	if (!(values->lod_min_clamp >= 0.0f))
		return "lodMinClamp is less than 0";
	if (!(values->lod_max_clamp >= values->lod_min_clamp))
		return "lodMaxClamp is less than lodMinClamp";

	/* At least one sample. */
	if (values->max_anisotropy < 1)
		return "maxAnisotropy is less than 1";

	/* Anisotropic filtering mixes texels in every way. */
	if (values->max_anisotropy > 1) {
		if (values->mag_filter != WEBGPU_FILTER_LINEAR ||
		    values->min_filter != WEBGPU_FILTER_LINEAR ||
		    values->mipmap_filter != WEBGPU_FILTER_LINEAR)
			return "maxAnisotropy above 1 needs linear magFilter, minFilter and mipmapFilter";
	}

	/* The sampler can be made. */
	return NULL;
}

/* Records whether a sampler compares and whether any of its filters mixes texels. */
static void
webgpu_sampler_marks(
	struct webgpu_sampler *sampler)
{
	/* A compare function makes it a comparison sampler. */
	sampler->comparison = 0;
	if (sampler->values.compare != WEBGPU_COMPARE_NONE)
		sampler->comparison = 1;

	/* Any linear filter makes it a filtering one. */
	sampler->filtering = 0;
	if (sampler->values.mag_filter == WEBGPU_FILTER_LINEAR)
		sampler->filtering = 1;
	else if (sampler->values.min_filter == WEBGPU_FILTER_LINEAR)
		sampler->filtering = 1;
	else if (sampler->values.mipmap_filter == WEBGPU_FILTER_LINEAR)
		sampler->filtering = 1;
}

/* Has the backend make what an object needs, and makes the object invalid if it cannot. */
static void
webgpu_sampler_make(
	struct webgpu_device *device,
	struct webgpu_object *object,
	const char *failure)
{
	struct webgpu_session *session;
	const char *why;
	int error;

	/* What the backend keeps for it. */
	session = device->session;
	why = failure;
	error = session->backend->make(session->native, object, &why);
	if (error != 0) {
		object->invalid = 1;
		webgpu_report_failure(device, error, why);
	}
}

/* Raises a validation error that names a sampler or a query set. */
static void
webgpu_sampler_report(
	struct webgpu_device *device,
	const struct webgpu_object *object,
	const char *refusal)
{
	char name[WEBGPU_NAME_ROOM];

	/* The name, then what was wrong. */
	webgpu_object_name(object, name, sizeof(name));
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s: %s", name, refusal);
}
