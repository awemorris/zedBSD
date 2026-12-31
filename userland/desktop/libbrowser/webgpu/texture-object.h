/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The device's side of a WebGPU texture and its views: createTexture,
 * createView, the view a texture given directly stands for, and destroy.
 *
 * The rules of the shapes are those of texture.c; here are the objects that
 * hold them.  A view holds its texture.  Destroying a texture frees its
 * memory on the GPU; its views remain, and what uses them is refused when it
 * is submitted.
 *
 * Only the thread that runs the device timeline touches a texture or a view.
 */

#ifndef KEILAND_BROWSER_WEBGPU_TEXTURE_OBJECT_H
#define KEILAND_BROWSER_WEBGPU_TEXTURE_OBJECT_H

#include "webgpu/device.h"
#include "webgpu/object.h"
#include "webgpu/texture.h"
#include "webgpu/usage.h"

#include <stdint.h>

/* What a page asks of createTexture. */
struct webgpu_texture_descriptor {
	struct webgpu_texture_shape shape;	/* view_formats is the caller's: create copies it */
	enum webgpu_view_dimension bound_as;	/* textureBindingViewDimension; DEFAULT when left out */
	const char *label;
};

/*
 * What a page asks of createView.  A member of the shape the page left out
 * holds its default value, as webgpu_view_resolve reads it.
 */
struct webgpu_view_descriptor {
	struct webgpu_view_shape shape;
	uint8_t swizzled;			/* swizzle is not "rgba" */
	const char *label;
};

/*
 * A texture.  The shape is the one it was made with; the backend keeps its
 * record of use and of which parts have been written.
 */
struct webgpu_texture {
	struct webgpu_object object;
	struct webgpu_texture_shape shape;	/* view_formats is the texture's own copy */
	enum webgpu_view_dimension bound_as;	/* compatibility: the only dimension it is bound as; else DEFAULT */
	struct webgpu_track track;		/* the backend's */
	uint8_t *cleared;			/* the backend's: a bit for each level of each layer, set once written */
};

/* A view of a texture, which it holds; no default is left in its shape. */
struct webgpu_view {
	struct webgpu_object object;
	struct webgpu_texture *texture;		/* held */
	struct webgpu_view_shape shape;		/* resolved */
	struct webgpu_extent render;		/* of a view that can be drawn into: the size of its base level */
};

/* Making and ending a texture (texture-object.c). */
void webgpu_texture_create(struct webgpu_device *device, struct webgpu_texture *texture, const struct webgpu_texture_descriptor *descriptor);
void webgpu_texture_destroy(struct webgpu_texture *texture);
void webgpu_texture_free(struct webgpu_object *object);

/* The views of a texture (texture-object.c). */
void webgpu_view_create(struct webgpu_texture *texture, struct webgpu_view *view, const struct webgpu_view_descriptor *descriptor);
struct webgpu_view *webgpu_texture_view(struct webgpu_texture *texture);
void webgpu_view_free(struct webgpu_object *object);

#endif
