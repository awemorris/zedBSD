/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A WebGPU shader module: createShaderModule, getCompilationInfo, the entry
 * points of a module and what an entry point asks of a pipeline layout.
 *
 * The source is read, checked and validated by a job of the parse threads, so
 * that the modules a page makes in a row are worked on side by side.  The
 * errors are raised where the module was made: before the device's thread runs
 * any other command, webgpu_session_settle waits for every module that is not
 * read yet, in the order they were made.  A job touches only its own reading,
 * never the object.
 *
 * Only the thread that runs the device timeline touches a module.
 */

#ifndef KEILAND_BROWSER_WEBGPU_MODULE_H
#define KEILAND_BROWSER_WEBGPU_MODULE_H

#include "base/base.h"
#include "webgpu/device.h"
#include "webgpu/layout-object.h"
#include "webgpu/object.h"
#include "wgsl/validate.h"

#include <stddef.h>
#include <stdint.h>

struct webgpu_reading;
struct webgpu_session;

/* The most bytes of the source of a module; a longer one is an internal error. */
#define WEBGPU_MODULE_SOURCE_MOST	(16U * 1024U * 1024U)

/* The kind of a GPUCompilationMessage. */
enum webgpu_message_type {
	WEBGPU_MESSAGE_ERROR,
	WEBGPU_MESSAGE_WARNING,
	WEBGPU_MESSAGE_INFO
};

/*
 * One message of a compilation, as an INFORMATION reply carries it.  The line
 * and the column count from 1, the column, the offset and the length are in
 * UTF-16 units, and all four are 0 for a message of no place.  The data of the
 * reply is state messages followed by their texts; text is where a message's
 * starts, from the start of the data, and it ends with a NUL.
 */
struct webgpu_message {
	enum webgpu_message_type type;
	uint32_t line, column;
	uint32_t offset, length;
	uint32_t text;
};

/*
 * A GPUShaderModule.  It has its reading from createShaderModule to its last
 * hold; a good one has the validation of it once the reading has been waited
 * for.
 */
struct webgpu_module {
	struct webgpu_object object;
	struct webgpu_reading *reading;		/* NULL when the source is not read at all */
	const struct wgsl_validated *validated;	/* of a good module, once waited for */
	uint8_t queued;				/* the job was taken by the queue, so it is waited for and dropped there */
	uint8_t waited;				/* the reading is over and its error has been raised */
};

/* A resource an entry point uses, and what it asks of the layout. */
struct webgpu_need {
	uint32_t variable;		/* the VAR node */
	uint32_t group, binding;
	uint8_t kind;			/* enum webgpu_binding_kind */
	uint8_t comparison;		/* a comparison sampler */
	uint8_t multisampled, depth;	/* of a texture */
	uint8_t scalar;			/* of a sampled texture: enum webgpu_sample_type FLOAT, SINT or UINT */
	uint8_t dimension;		/* enum webgpu_view_dimension, of a texture */
	uint8_t access;			/* enum webgpu_store_access, of a storage texture */
	uint8_t sampled;		/* a call uses the texture with a sampler */
	uint32_t format;		/* enum webgpu_format, of a storage texture */
	uint64_t least;			/* the smallest buffer */
};

/* Making, reading and ending a module (module.c). */
void webgpu_module_create(struct webgpu_device *device, struct webgpu_module *module, char *source, size_t length, const char *label);
void webgpu_module_info(struct webgpu_module *module, uint64_t promise);
int webgpu_module_ready(struct webgpu_module *module);
const struct wgsl_entry *webgpu_module_entry(struct webgpu_module *module, enum wgsl_shader stage, const char *name, size_t length, char *text, size_t room);
void webgpu_module_free(struct webgpu_object *object);

/* The resources of an entry point, by group and binding (module-needs.c). */
int webgpu_module_needs(const struct webgpu_module *module, const struct wgsl_entry *entry, struct wb_vector *needs);

#endif
