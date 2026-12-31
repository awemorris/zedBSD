/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The device's side of a WebGPU sampler and query set: createSampler,
 * createQuerySet and the destroy of a query set.
 *
 * Only the thread that runs the device timeline touches them.
 */

#ifndef KEILAND_BROWSER_WEBGPU_SAMPLER_H
#define KEILAND_BROWSER_WEBGPU_SAMPLER_H

#include "webgpu/device.h"
#include "webgpu/object.h"

#include <stdint.h>

/* The most queries of a query set. */
#define WEBGPU_QUERIES_MOST	4096U

/* How coordinates past an edge are read, in the order of GPUAddressMode. */
enum webgpu_address {
	WEBGPU_ADDRESS_CLAMP_TO_EDGE,
	WEBGPU_ADDRESS_REPEAT,
	WEBGPU_ADDRESS_MIRROR_REPEAT
};

/* How texels are mixed, within a level or between levels, in the order of GPUFilterMode and GPUMipmapFilterMode. */
enum webgpu_filter {
	WEBGPU_FILTER_NEAREST,
	WEBGPU_FILTER_LINEAR
};

/* What a comparison sampler tests, in the order of GPUCompareFunction after the absent one. */
enum webgpu_compare {
	WEBGPU_COMPARE_NONE,
	WEBGPU_COMPARE_NEVER,
	WEBGPU_COMPARE_LESS,
	WEBGPU_COMPARE_EQUAL,
	WEBGPU_COMPARE_LESS_EQUAL,
	WEBGPU_COMPARE_GREATER,
	WEBGPU_COMPARE_NOT_EQUAL,
	WEBGPU_COMPARE_GREATER_EQUAL,
	WEBGPU_COMPARE_ALWAYS
};

/* What a query set counts, in the order of GPUQueryType. */
enum webgpu_query_type {
	WEBGPU_QUERY_OCCLUSION,
	WEBGPU_QUERY_TIMESTAMP
};

/* The values a sampler is made with; the page's side puts in the defaults. */
struct webgpu_sampler_values {
	enum webgpu_address address_u, address_v, address_w;
	enum webgpu_filter mag_filter, min_filter, mipmap_filter;
	float lod_min_clamp, lod_max_clamp;
	enum webgpu_compare compare;
	uint16_t max_anisotropy;
};

/* What a page asks of createSampler. */
struct webgpu_sampler_descriptor {
	struct webgpu_sampler_values values;
	const char *label;
};

/* A sampler: its values, and whether it compares and whether it mixes texels. */
struct webgpu_sampler {
	struct webgpu_object object;
	struct webgpu_sampler_values values;
	uint8_t comparison;
	uint8_t filtering;
};

/* What a page asks of createQuerySet. */
struct webgpu_query_set_descriptor {
	enum webgpu_query_type type;
	uint32_t count;
	const char *label;
};

/* A query set: a number of counters of one type. */
struct webgpu_query_set {
	struct webgpu_object object;
	enum webgpu_query_type type;
	uint32_t count;
};

/* Making a sampler (sampler.c). */
void webgpu_sampler_create(struct webgpu_device *device, struct webgpu_sampler *sampler, const struct webgpu_sampler_descriptor *descriptor);

/* Making and ending a query set (sampler.c). */
void webgpu_query_set_create(struct webgpu_device *device, struct webgpu_query_set *query_set, const struct webgpu_query_set_descriptor *descriptor);
void webgpu_query_set_destroy(struct webgpu_query_set *query_set);

#endif
