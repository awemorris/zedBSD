/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vertex formats of WebGPU, the layouts of the vertex buffers a render
 * pipeline asks for, and their checks against the inputs of its vertex shader.
 *
 * The values of the page's enums are numbers from 0 in the order of the
 * interface.  Only the thread that runs the device timeline calls the checks.
 */

#ifndef KEILAND_BROWSER_WEBGPU_VERTEX_H
#define KEILAND_BROWSER_WEBGPU_VERTEX_H

#include "webgpu/device.h"
#include "webgpu/stage.h"

#include <stddef.h>
#include <stdint.h>

/* GPUVertexFormat; the value is the index of its row in the table. */
enum webgpu_vertex_format {
	WEBGPU_VERTEX_UINT8,
	WEBGPU_VERTEX_UINT8X2,
	WEBGPU_VERTEX_UINT8X4,
	WEBGPU_VERTEX_SINT8,
	WEBGPU_VERTEX_SINT8X2,
	WEBGPU_VERTEX_SINT8X4,
	WEBGPU_VERTEX_UNORM8,
	WEBGPU_VERTEX_UNORM8X2,
	WEBGPU_VERTEX_UNORM8X4,
	WEBGPU_VERTEX_SNORM8,
	WEBGPU_VERTEX_SNORM8X2,
	WEBGPU_VERTEX_SNORM8X4,
	WEBGPU_VERTEX_UINT16,
	WEBGPU_VERTEX_UINT16X2,
	WEBGPU_VERTEX_UINT16X4,
	WEBGPU_VERTEX_SINT16,
	WEBGPU_VERTEX_SINT16X2,
	WEBGPU_VERTEX_SINT16X4,
	WEBGPU_VERTEX_UNORM16,
	WEBGPU_VERTEX_UNORM16X2,
	WEBGPU_VERTEX_UNORM16X4,
	WEBGPU_VERTEX_SNORM16,
	WEBGPU_VERTEX_SNORM16X2,
	WEBGPU_VERTEX_SNORM16X4,
	WEBGPU_VERTEX_FLOAT16,
	WEBGPU_VERTEX_FLOAT16X2,
	WEBGPU_VERTEX_FLOAT16X4,
	WEBGPU_VERTEX_FLOAT32,
	WEBGPU_VERTEX_FLOAT32X2,
	WEBGPU_VERTEX_FLOAT32X3,
	WEBGPU_VERTEX_FLOAT32X4,
	WEBGPU_VERTEX_UINT32,
	WEBGPU_VERTEX_UINT32X2,
	WEBGPU_VERTEX_UINT32X3,
	WEBGPU_VERTEX_UINT32X4,
	WEBGPU_VERTEX_SINT32,
	WEBGPU_VERTEX_SINT32X2,
	WEBGPU_VERTEX_SINT32X3,
	WEBGPU_VERTEX_SINT32X4,
	WEBGPU_VERTEX_UNORM10_10_10_2,
	WEBGPU_VERTEX_UNORM8X4_BGRA,
	WEBGPU_VERTEX_SNORM10_10_10_2,
	WEBGPU_VERTEX_FORMAT_COUNT
};

/* What a shader reads from a vertex format: normalized and float ones are floats. */
enum webgpu_vertex_kind {
	WEBGPU_VERTEX_KIND_FLOAT,
	WEBGPU_VERTEX_KIND_UINT,
	WEBGPU_VERTEX_KIND_SINT
};

/* The properties of one vertex format: a row of the constant table. */
struct webgpu_vertex_format_info {
	const char *name;		/* as a page writes it */
	uint8_t bytes, components;
	enum webgpu_vertex_kind kind;
};

/* GPUVertexAttribute. */
struct webgpu_vertex_attribute {
	uint64_t offset;
	uint32_t format;		/* enum webgpu_vertex_format */
	uint32_t location;		/* shaderLocation */
};

/*
 * One entry of GPUVertexState's buffers.  A null entry has used 0; the
 * attributes of the others are count of the pipeline's list from first.
 */
struct webgpu_vertex_buffer {
	uint64_t stride;		/* arrayStride */
	uint32_t step;			/* GPUVertexStepMode: 0 vertex, 1 instance */
	uint32_t first, count;
	uint8_t used;
};

/* The table and the checks (vertex.c). */
const struct webgpu_vertex_format_info *webgpu_vertex_format_info(uint32_t format);
uint32_t webgpu_vertex_buffer_count(const struct webgpu_vertex_buffer *buffers, uint32_t count);
int webgpu_vertex_check(const struct webgpu_device *device, const struct webgpu_vertex_buffer *buffers, uint32_t count, const struct webgpu_vertex_attribute *attributes, const struct webgpu_stage *stage, char *text, size_t room);

#endif
