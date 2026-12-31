/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What every object of the WebGPU device timeline has in common: its kind,
 * the holds that keep it alive, its number, its device, its label, and
 * whether it can still be used.
 *
 * The page's thread makes an object zeroed with webgpu_object_make and only
 * passes its address on; from its first command on, everything in it belongs
 * to the thread that runs the device timeline.  So the holds are plain
 * counts.  An object holds its device and whatever else it is made of, and
 * is freed when its last hold goes.  A device lists its objects that have
 * memory of their own on the GPU, so that destroy() of it can give that back.
 *
 * Nothing here knows about a GPU, the heap or JavaScript.
 */

#ifndef KEILAND_BROWSER_WEBGPU_OBJECT_H
#define KEILAND_BROWSER_WEBGPU_OBJECT_H

#include <stddef.h>
#include <stdint.h>

/* The most bytes of a label that are kept. */
#define WEBGPU_LABEL_MOST	256U

/* The room a name of webgpu_object_name needs for any label. */
#define WEBGPU_NAME_ROOM	320U

/* The kind of a GPUError, and of the error scope that catches it. */
enum webgpu_error {
	WEBGPU_ERROR_NONE,
	WEBGPU_ERROR_VALIDATION,
	WEBGPU_ERROR_MEMORY,
	WEBGPU_ERROR_INTERNAL
};

/* What an object is; the value is the index of its row in the table of object.c. */
enum webgpu_kind {
	WEBGPU_KIND_DEVICE,
	WEBGPU_KIND_BUFFER,
	WEBGPU_KIND_TEXTURE,
	WEBGPU_KIND_VIEW,
	WEBGPU_KIND_SAMPLER,
	WEBGPU_KIND_QUERY_SET,
	WEBGPU_KIND_GROUP_LAYOUT,
	WEBGPU_KIND_PIPELINE_LAYOUT,
	WEBGPU_KIND_GROUP,
	WEBGPU_KIND_MODULE,
	WEBGPU_KIND_COMPUTE_PIPELINE,
	WEBGPU_KIND_RENDER_PIPELINE,
	WEBGPU_KIND_ENCODER,
	WEBGPU_KIND_COMPUTE_PASS,
	WEBGPU_KIND_RENDER_PASS,
	WEBGPU_KIND_COMMANDS,
	WEBGPU_KIND_BUNDLE_ENCODER,
	WEBGPU_KIND_BUNDLE,
	WEBGPU_KIND_COUNT
};

struct webgpu_device;

/*
 * The beginning of every object.  The struct of each kind has it as its first
 * member, so that a pointer to the object is a pointer to the whole.  An
 * instance lives as long as it has holds: one of the page's handle, and one of
 * each object that is made of it.
 */
struct webgpu_object {
	enum webgpu_kind kind;
	uint32_t holds;
	uint64_t id;			/* never used again in the session: 0 before it is set up */
	struct webgpu_device *device;	/* held, except by the device itself */
	char *label;
	void *native;			/* the backend's */
	uint8_t invalid;
	uint8_t destroyed;
	struct webgpu_object *orphan_next;	/* the page's: the next handle whose release could not be sent */
	struct webgpu_object *resource_next, *resource_previous;	/* a buffer, texture or query set: the others of its device */
	uint64_t used_by;		/* the number of the list of commands that named it last (encoder.h) */
};

/* Making, setting up and keeping an object (object.c). */
struct webgpu_object *webgpu_object_make(enum webgpu_kind kind);
void webgpu_object_begin(struct webgpu_object *object, struct webgpu_device *device, const char *label);
void webgpu_object_hold(struct webgpu_object *object);
void webgpu_object_release(struct webgpu_object *object);

/* What an object is to its users (object.c). */
int webgpu_object_usable(const struct webgpu_object *object, const struct webgpu_device *device);
void webgpu_object_label(struct webgpu_object *object, const char *label);
void webgpu_object_name(const struct webgpu_object *object, char *text, size_t room);
char *webgpu_text_copy(const char *text, size_t most);

#endif
