/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The framebuffers a page makes.  OpenGL ES takes attachments of unlike sizes,
 * and loses what is attached when its name is deleted, so the layer keeps the
 * table of each framebuffer's places, holds what is in them and decides
 * itself whether one is complete.
 */

#include "webgl/internal.h"

#include <string.h>

static int framebuffer_place(const struct webgl_context *context, GLenum attachment);
static int framebuffer_colour_index(unsigned place);
static unsigned framebuffer_colour_place(unsigned colour);
static void framebuffer_buffers_give(const struct webgl_context *context, const struct webgl_framebuffer *framebuffer);
static int framebuffer_colour_twice(const struct webgl_framebuffer *framebuffer);
static struct webgl_framebuffer *framebuffer_in_use(struct webgl_context *context, const char *function);
static void framebuffer_attach(struct webgl_framebuffer *framebuffer, unsigned place, struct webgl_object *object, GLenum face);
static void framebuffer_let_go(struct webgl_attachment *attachment);
static unsigned *framebuffer_count(struct webgl_object *object);
static void framebuffer_apply(const struct webgl_framebuffer *framebuffer, unsigned place);
static void framebuffer_give(const struct webgl_attachment *attachment, GLenum point);
static GLenum framebuffer_status(const struct webgl_context *context, const struct webgl_framebuffer *framebuffer);
static int framebuffer_image(const struct webgl_context *context, const struct webgl_attachment *attachment, unsigned place, GLsizei *width, GLsizei *height);
static int framebuffer_texture_fits(const struct webgl_context *context, const struct webgl_texture_level *level, unsigned place);
static GLenum framebuffer_type(const struct webgl_attachment *attachment);
static int framebuffer_cube_complete(const struct webgl_texture *texture);

/*
 * Makes a framebuffer for the page, with one hold; a lost context's has no GL
 * name.  NULL when there is no memory.
 */
struct webgl_object *
webgl_create_framebuffer(
	struct webgl_context *context)
{
	struct webgl_object *object;
	struct webgl_framebuffer *made;
	GLuint name;
	int lost;
	int begun;

	/* A lost context gives an object OpenGL ES knows nothing of. */
	lost = webgl_context_lost(context);
	if (lost) {
		object = webgl_context_lost_object(context, WEBGL_FRAMEBUFFER, sizeof(struct webgl_framebuffer));
		return object;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return NULL;

	/* The name of OpenGL ES's framebuffer. */
	name = 0U;
	glGenFramebuffers(1, &name);
	if (name == 0U) {
		webgl_error(context, "createFramebuffer", GL_OUT_OF_MEMORY, "no memory for a framebuffer");
		return NULL;
	}

	/* The object the page holds, with nothing in it; without memory the name goes back. */
	object = webgl_object_make(context, WEBGL_FRAMEBUFFER, sizeof(struct webgl_framebuffer), name);
	if (object == NULL) {
		glDeleteFramebuffers(1, &name);
		webgl_error(context, "createFramebuffer", GL_OUT_OF_MEMORY, "no memory for a framebuffer");
		return NULL;
	}

	/* Draw buffer 0 alone writes, as in OpenGL ES's new framebuffer. */
	made = (struct webgl_framebuffer *)object;
	made->drawn = 1U;

	/* Succeeded: a framebuffer. */
	return object;
}

/*
 * Deletes a framebuffer: the drawing buffer takes its place when it is in
 * use, and it lets go of what is in it.  The object stays while it is held.
 */
void
webgl_delete_framebuffer(
	struct webgl_context *context,
	struct webgl_object *framebuffer)
{
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing, and neither does deleting nothing or again. */
	lost = webgl_context_lost(context);
	if (lost)
		return;
	if (framebuffer == NULL)
		return;
	if (framebuffer->deleted)
		return;
	usable = webgl_object_check(context, framebuffer, WEBGL_FRAMEBUFFER, "deleteFramebuffer");
	if (!usable)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* A hold of this call's own keeps the object while the binding lets go. */
	webgl_object_retain(framebuffer);
	if (context->bindings.framebuffer == framebuffer)
		webgl_bind_framebuffer(context, GL_FRAMEBUFFER, NULL);

	/* What is in it goes with OpenGL ES's framebuffer. */
	webgl_framebuffer_end(framebuffer);
	glDeleteFramebuffers(1, &framebuffer->name);
	framebuffer->name = 0U;
	framebuffer->deleted = 1;
	webgl_object_drop(framebuffer);
}

/*
 * Tells whether an object is a framebuffer of this context that was bound once
 * and not deleted.
 */
int
webgl_is_framebuffer(
	struct webgl_context *context,
	const struct webgl_object *framebuffer)
{
	const struct webgl_framebuffer *bound;
	int lost;

	/* A lost context has no framebuffers. */
	lost = webgl_context_lost(context);
	if (lost)
		return 0;

	/* A framebuffer of this context that is still there. */
	if (framebuffer == NULL)
		return 0;
	if (framebuffer->context != context)
		return 0;
	if (framebuffer->kind != WEBGL_FRAMEBUFFER)
		return 0;
	if (framebuffer->deleted)
		return 0;

	/* One that was never bound is not a framebuffer yet. */
	bound = (const struct webgl_framebuffer *)framebuffer;
	if (!bound->bound_once)
		return 0;

	/* Succeeded: it is one. */
	return 1;
}

/*
 * Binds a framebuffer of the page's to draw to and read, or the drawing
 * buffer for NULL.
 */
void
webgl_bind_framebuffer(
	struct webgl_context *context,
	GLenum target,
	struct webgl_object *framebuffer)
{
	struct webgl_framebuffer *bound;
	GLuint name;
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The one target of WebGL 1. */
	if (target != GL_FRAMEBUFFER) {
		webgl_error(context, "bindFramebuffer", GL_INVALID_ENUM, "target is not FRAMEBUFFER");
		return;
	}

	/* A framebuffer of this context. */
	if (framebuffer != NULL) {
		usable = webgl_object_check(context, framebuffer, WEBGL_FRAMEBUFFER, "bindFramebuffer");
		if (!usable)
			return;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The new one is held before the old one is let go, so that binding the same one again keeps it. */
	name = context->drawbuffer.framebuffer;
	if (framebuffer != NULL) {
		bound = (struct webgl_framebuffer *)framebuffer;
		bound->bound_once = 1;
		webgl_object_retain(framebuffer);
		name = framebuffer->name;
	}
	webgl_object_drop(context->bindings.framebuffer);
	context->bindings.framebuffer = framebuffer;
	glBindFramebuffer(GL_FRAMEBUFFER, name);

	/* The tests and the alpha follow what is drawn to. */
	webgl_state_target_changed(context);
}

/*
 * Tells whether what is drawn to is complete.  A lost context gives
 * FRAMEBUFFER_UNSUPPORTED, a refused call 0.
 */
GLenum
webgl_check_framebuffer_status(
	struct webgl_context *context,
	GLenum target)
{
	const struct webgl_framebuffer *framebuffer;
	GLenum status;
	int lost;
	int begun;

	/* A lost context has no framebuffer it can use. */
	lost = webgl_context_lost(context);
	if (lost)
		return GL_FRAMEBUFFER_UNSUPPORTED;

	/* The one target of WebGL 1. */
	if (target != GL_FRAMEBUFFER) {
		webgl_error(context, "checkFramebufferStatus", GL_INVALID_ENUM, "target is not FRAMEBUFFER");
		return 0U;
	}

	/* The drawing buffer is always complete. */
	if (context->bindings.framebuffer == NULL)
		return GL_FRAMEBUFFER_COMPLETE;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return GL_FRAMEBUFFER_UNSUPPORTED;

	/* The page's framebuffer, from what is in it. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	status = framebuffer_status(context, framebuffer);

	/* Succeeded: the status. */
	return status;
}

/*
 * Attaches level 0 of an image of a texture to a place of the framebuffer in
 * use; a NULL texture empties the place.
 */
void
webgl_framebuffer_texture_2d(
	struct webgl_context *context,
	GLenum target,
	GLenum attachment,
	GLenum face,
	struct webgl_object *texture,
	GLint level)
{
	struct webgl_framebuffer *framebuffer;
	const struct webgl_texture *attached;
	GLenum kind;
	int place;
	int image;
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target and the place. */
	if (target != GL_FRAMEBUFFER) {
		webgl_error(context, "framebufferTexture2D", GL_INVALID_ENUM, "target is not FRAMEBUFFER");
		return;
	}
	place = framebuffer_place(context, attachment);
	if (place < 0) {
		webgl_error(context, "framebufferTexture2D", GL_INVALID_ENUM, "attachment is not an attachment point");
		return;
	}

	/* The image and the level, which an emptying of the place does not look at. */
	if (texture != NULL) {
		image = webgl_texture_image_target(face);
		if (!image) {
			webgl_error(context, "framebufferTexture2D", GL_INVALID_ENUM, "textarget is not a texture image target");
			return;
		}
		if (level != 0) {
			webgl_error(context, "framebufferTexture2D", GL_INVALID_VALUE, "level is not 0");
			return;
		}
	}

	/* A framebuffer to attach to, and a texture of the image's sort. */
	framebuffer = framebuffer_in_use(context, "framebufferTexture2D");
	if (framebuffer == NULL)
		return;
	if (texture != NULL) {
		usable = webgl_object_check(context, texture, WEBGL_TEXTURE, "framebufferTexture2D");
		if (!usable)
			return;
		kind = GL_TEXTURE_CUBE_MAP;
		if (face == GL_TEXTURE_2D)
			kind = GL_TEXTURE_2D;
		attached = (const struct webgl_texture *)texture;
		if (attached->target != kind) {
			webgl_error(context, "framebufferTexture2D", GL_INVALID_OPERATION, "the texture is not of textarget's sort");
			return;
		}
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	framebuffer_attach(framebuffer, (unsigned)place, texture, face);
}

/*
 * Attaches a renderbuffer to a place of the framebuffer in use; NULL empties
 * the place.
 */
void
webgl_framebuffer_renderbuffer(
	struct webgl_context *context,
	GLenum target,
	GLenum attachment,
	GLenum renderbuffer_target,
	struct webgl_object *renderbuffer)
{
	struct webgl_framebuffer *framebuffer;
	const struct webgl_renderbuffer *attached;
	int place;
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The targets and the place. */
	if (target != GL_FRAMEBUFFER || renderbuffer_target != GL_RENDERBUFFER) {
		webgl_error(context, "framebufferRenderbuffer", GL_INVALID_ENUM, "a target is wrong");
		return;
	}
	place = framebuffer_place(context, attachment);
	if (place < 0) {
		webgl_error(context, "framebufferRenderbuffer", GL_INVALID_ENUM, "attachment is not an attachment point");
		return;
	}

	/* A framebuffer to attach to, and a renderbuffer that was bound once. */
	framebuffer = framebuffer_in_use(context, "framebufferRenderbuffer");
	if (framebuffer == NULL)
		return;
	if (renderbuffer != NULL) {
		usable = webgl_object_check(context, renderbuffer, WEBGL_RENDERBUFFER, "framebufferRenderbuffer");
		if (!usable)
			return;
		attached = (const struct webgl_renderbuffer *)renderbuffer;
		if (!attached->bound_once) {
			webgl_error(context, "framebufferRenderbuffer", GL_INVALID_OPERATION, "the renderbuffer was never bound");
			return;
		}
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	framebuffer_attach(framebuffer, (unsigned)place, renderbuffer, 0U);
}

/*
 * Answers getFramebufferAttachmentParameter for the framebuffer in use.  A
 * place with nothing answers only its type.  A refused question gives nothing.
 */
void
webgl_get_framebuffer_attachment_parameter(
	struct webgl_context *context,
	GLenum target,
	GLenum attachment,
	GLenum parameter,
	struct webgl_value *value)
{
	const struct webgl_framebuffer *framebuffer;
	const struct webgl_attachment *found;
	GLenum type;
	int place;
	int lost;
	int texture;
	int component;

	/* A refused question gives nothing. */
	memset(value, 0, sizeof(*value));

	/* A lost context gives nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target, a framebuffer of the page's and a place of it. */
	if (target != GL_FRAMEBUFFER) {
		webgl_error(context, "getFramebufferAttachmentParameter", GL_INVALID_ENUM, "target is not FRAMEBUFFER");
		return;
	}
	framebuffer = framebuffer_in_use(context, "getFramebufferAttachmentParameter");
	if (framebuffer == NULL)
		return;
	place = framebuffer_place(context, attachment);
	if (place < 0) {
		webgl_error(context, "getFramebufferAttachmentParameter", GL_INVALID_ENUM, "attachment is not an attachment point");
		return;
	}
	found = &framebuffer->places[place];
	texture = 0;
	if (found->object != NULL && found->object->kind == WEBGL_TEXTURE)
		texture = 1;

	/* The component type is a question only once an extension of drawing into floats is on. */
	component = 0;
	if (parameter == GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE && (context->color_float || context->color_half_float))
		component = 1;
	if (component && attachment == GL_DEPTH_STENCIL_ATTACHMENT) {
		webgl_error(context, "getFramebufferAttachmentParameter", GL_INVALID_OPERATION, "a depth and stencil attachment has no one component type");
		return;
	}

	/* What is there, its object, and of a texture its level and face. */
	value->count = 1U;
	if (parameter == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE) {
		value->kind = WEBGL_VALUE_UINT;
		value->as.unsigneds[0] = GL_NONE;
		if (texture)
			value->as.unsigneds[0] = GL_TEXTURE;
		if (found->object != NULL && !texture)
			value->as.unsigneds[0] = GL_RENDERBUFFER;
	} else if (parameter == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME && found->object != NULL) {
		value->kind = WEBGL_VALUE_OBJECT;
		value->as.object = found->object;
	} else if (parameter == GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL && texture) {
		value->kind = WEBGL_VALUE_INT;
		value->as.integers[0] = found->level;
	} else if (parameter == GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE && texture) {
		value->kind = WEBGL_VALUE_UINT;
		value->as.unsigneds[0] = 0U;
		if (found->face != GL_TEXTURE_2D)
			value->as.unsigneds[0] = found->face;
	} else if (component && found->object != NULL) {
		value->kind = WEBGL_VALUE_UINT;
		value->as.unsigneds[0] = GL_UNSIGNED_NORMALIZED;
		type = framebuffer_type(found);
		if (type != GL_UNSIGNED_BYTE)
			value->as.unsigneds[0] = GL_FLOAT;
	} else {
		value->count = 0U;
		webgl_error(context, "getFramebufferAttachmentParameter", GL_INVALID_ENUM, "pname is not a parameter of what is attached");
	}
}

/*
 * Tells whether the framebuffer in use can be drawn to and read, else records
 * INVALID_FRAMEBUFFER_OPERATION.  The context is current.
 */
int
webgl_framebuffer_usable(
	struct webgl_context *context,
	const char *function)
{
	const struct webgl_framebuffer *framebuffer;
	GLenum status;

	/* The drawing buffer always can. */
	if (context->bindings.framebuffer == NULL)
		return 1;

	/* The page's, from what is in it. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	status = framebuffer_status(context, framebuffer);
	if (status != GL_FRAMEBUFFER_COMPLETE) {
		webgl_error(context, function, GL_INVALID_FRAMEBUFFER_OPERATION, "the framebuffer is not complete");
		return 0;
	}

	/* Succeeded: it can. */
	return 1;
}

/*
 * Tells whether the framebuffer in use has a stencil: the drawing buffer's
 * when the page asked for one, a page's framebuffer's when something is in
 * its stencil or its depth and stencil place.
 */
int
webgl_framebuffer_has_stencil(
	const struct webgl_context *context)
{
	const struct webgl_framebuffer *framebuffer;

	/* The drawing buffer's was settled when the context was made. */
	if (context->bindings.framebuffer == NULL)
		return context->attributes.stencil;

	/* The page's has one when either place that holds stencil is filled. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	if (framebuffer->places[WEBGL_PLACE_STENCIL].object != NULL)
		return 1;
	if (framebuffer->places[WEBGL_PLACE_DEPTH_STENCIL].object != NULL)
		return 1;

	/* Succeeded: none. */
	return 0;
}

/*
 * Gives the size of what is drawn to and read now; 0 by 0 for a framebuffer
 * with nothing that has a size.
 */
void
webgl_framebuffer_extent(
	const struct webgl_context *context,
	GLsizei *width,
	GLsizei *height)
{
	const struct webgl_framebuffer *framebuffer;
	unsigned place;
	int image;

	/* The drawing buffer's. */
	*width = (GLsizei)context->drawbuffer.width;
	*height = (GLsizei)context->drawbuffer.height;
	if (context->bindings.framebuffer == NULL)
		return;

	/* Every place of a complete framebuffer has the same size: the first one's. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	for (place = 0U; place < WEBGL_PLACES; place++) {
		if (framebuffer->places[place].object == NULL)
			continue;
		image = framebuffer_image(context, &framebuffer->places[place], place, width, height);
		if (image)
			return;
	}

	/* Nothing with a size. */
	*width = 0;
	*height = 0;
}

/*
 * Gives the colour format of what is drawn to and read now: GL_RGBA, GL_RGB,
 * or 0 for a framebuffer without colour.
 */
GLenum
webgl_framebuffer_colour(
	const struct webgl_context *context)
{
	const struct webgl_framebuffer *framebuffer;
	const struct webgl_attachment *attachment;
	const struct webgl_texture_level *level;
	const struct webgl_renderbuffer *renderbuffer;
	GLsizei width;
	GLsizei height;
	int image;

	/* The drawing buffer's, with or without alpha. */
	if (context->bindings.framebuffer == NULL) {
		if (context->attributes.alpha)
			return GL_RGBA;
		return GL_RGB;
	}

	/* A colour place that has an image. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	attachment = &framebuffer->places[WEBGL_PLACE_COLOR];
	if (attachment->object == NULL)
		return 0U;
	image = framebuffer_image(context, attachment, WEBGL_PLACE_COLOR, &width, &height);
	if (!image)
		return 0U;

	/* A texture's own format; of the renderbuffers only RGB565 is without alpha. */
	if (attachment->object->kind == WEBGL_TEXTURE) {
		level = webgl_texture_level_find((const struct webgl_texture *)attachment->object, attachment->face, attachment->level);
		return level->format;
	}
	renderbuffer = (const struct webgl_renderbuffer *)attachment->object;
	if (renderbuffer->format == GL_RGB565)
		return GL_RGB;

	/* Succeeded: with alpha. */
	return GL_RGBA;
}

/*
 * Gives the type the colour of what is drawn to and read now is kept in:
 * GL_FLOAT or GL_HALF_FLOAT_OES for a page's framebuffer of floats, and
 * GL_UNSIGNED_BYTE for every other, also without colour.
 */
GLenum
webgl_framebuffer_colour_type(
	const struct webgl_context *context)
{
	const struct webgl_framebuffer *framebuffer;
	GLenum colour;
	GLenum type;

	/* The drawing buffer keeps bytes, and so does nothing to read. */
	colour = webgl_framebuffer_colour(context);
	if (colour == 0U || context->bindings.framebuffer == NULL)
		return GL_UNSIGNED_BYTE;

	/* The page's colour place. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	type = framebuffer_type(&framebuffer->places[WEBGL_PLACE_COLOR]);

	/* Succeeded: its type. */
	return type;
}

/*
 * The colours a draw writes into now (bit i draw buffer i): those whose draw
 * buffer is not NONE and, of a page's framebuffer, which have something.
 */
unsigned
webgl_framebuffer_targets(
	const struct webgl_context *context)
{
	const struct webgl_framebuffer *framebuffer;

	/* The drawing buffer's one. */
	if (context->bindings.framebuffer == NULL) {
		if (context->back_drawn)
			return 1U;
		return 0U;
	}

	/* Succeeded: the page's, from the notes of its places. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	return framebuffer->drawn & framebuffer->coloured;
}

/* Tells whether one of the colours a draw writes into keeps 32-bit floats.  The framebuffer in use is complete. */
int
webgl_framebuffer_floats_drawn(
	const struct webgl_context *context)
{
	const struct webgl_framebuffer *framebuffer;
	const struct webgl_attachment *attachment;
	unsigned targets;
	unsigned colour;
	GLenum type;

	/* The drawing buffer keeps bytes. */
	if (context->bindings.framebuffer == NULL)
		return 0;

	/* Each colour written. */
	framebuffer = (const struct webgl_framebuffer *)context->bindings.framebuffer;
	targets = webgl_framebuffer_targets(context);
	for (colour = 0U; colour < WEBGL_COLOURS; colour++) {
		if ((targets & (1U << colour)) == 0U)
			continue;
		attachment = &framebuffer->places[framebuffer_colour_place(colour)];
		type = framebuffer_type(attachment);
		if (type == GL_FLOAT)
			return 1;
	}

	/* Succeeded: none does. */
	return 0;
}

/*
 * Chooses the colours the draws and clears write into (drawBuffersWEBGL): of
 * the drawing buffer BACK or NONE alone, of a page's framebuffer NONE or
 * COLOR_ATTACHMENTi for draw buffer i, those past count being NONE.  Each
 * framebuffer keeps its own.
 */
void
webgl_draw_buffers(
	struct webgl_context *context,
	const char *function,
	const GLenum *list,
	GLsizei count)
{
	struct webgl_framebuffer *framebuffer;
	GLenum buffer;
	unsigned drawn;
	unsigned index;
	int lost;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* No more draw buffers than there are. */
	if (count < 0 || (unsigned)count > context->colours) {
		webgl_error(context, function, GL_INVALID_VALUE, "too many draw buffers");
		return;
	}

	/* The drawing buffer has one, BACK or NONE. */
	if (context->bindings.framebuffer == NULL) {
		if (count != 1 || (list[0] != GL_BACK && list[0] != GL_NONE)) {
			webgl_error(context, function, GL_INVALID_OPERATION, "the drawing buffer takes BACK or NONE alone");
			return;
		}
		begun = webgl_context_begin(context);
		if (begun != 0)
			return;

		/* Kept, and given to the framebuffer object that holds the picture. */
		context->back_drawn = list[0] == GL_BACK;
		buffer = GL_NONE;
		if (context->back_drawn)
			buffer = GL_COLOR_ATTACHMENT0;
		glDrawBuffers(1, &buffer);
		return;
	}

	/* Draw buffer i writes its own colour or nothing. */
	drawn = 0U;
	for (index = 0U; index < (unsigned)count; index++) {
		if (list[index] == GL_NONE)
			continue;
		if (list[index] != GL_COLOR_ATTACHMENT0 + index) {
			webgl_error(context, function, GL_INVALID_OPERATION, "draw buffer i takes COLOR_ATTACHMENTi or NONE");
			return;
		}
		drawn |= 1U << index;
	}

	/* OpenGL ES's framebuffer keeps them, so only a change is given. */
	framebuffer = (struct webgl_framebuffer *)context->bindings.framebuffer;
	if (drawn == framebuffer->drawn)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	framebuffer->drawn = drawn;
	framebuffer_buffers_give(context, framebuffer);
}

/*
 * Takes a texture or a renderbuffer that the page deletes out of every place
 * of the framebuffer in use.  The context is current.
 */
void
webgl_framebuffer_forget(
	struct webgl_context *context,
	const struct webgl_object *object)
{
	struct webgl_framebuffer *framebuffer;
	unsigned place;

	/* The drawing buffer holds nothing of the page's. */
	if (context->bindings.framebuffer == NULL)
		return;

	/* Each place that has it. */
	framebuffer = (struct webgl_framebuffer *)context->bindings.framebuffer;
	for (place = 0U; place < WEBGL_PLACES; place++) {
		if (framebuffer->places[place].object == object)
			framebuffer_attach(framebuffer, place, NULL, 0U);
	}
}

/*
 * Lets go of what is in a framebuffer, with no call of OpenGL ES.
 */
void
webgl_framebuffer_end(
	struct webgl_object *object)
{
	struct webgl_framebuffer *framebuffer;
	unsigned place;

	/* Each place's hold. */
	framebuffer = (struct webgl_framebuffer *)object;
	for (place = 0U; place < WEBGL_PLACES; place++)
		framebuffer_let_go(&framebuffer->places[place]);
}

/* The place of an attachment point the page may name, or -1 for another name. */
static int
framebuffer_place(
	const struct webgl_context *context,
	GLenum attachment)
{
	unsigned place;

	/* The colours past the first, those WEBGL_draw_buffers gives. */
	if (attachment > GL_COLOR_ATTACHMENT0 && attachment < GL_COLOR_ATTACHMENT0 + context->colours) {
		place = framebuffer_colour_place(attachment - GL_COLOR_ATTACHMENT0);
		return (int)place;
	}

	/* The four points of WebGL 1. */
	switch (attachment) {
	case GL_COLOR_ATTACHMENT0:
		return WEBGL_PLACE_COLOR;
	case GL_DEPTH_ATTACHMENT:
		return WEBGL_PLACE_DEPTH;
	case GL_STENCIL_ATTACHMENT:
		return WEBGL_PLACE_STENCIL;
	case GL_DEPTH_STENCIL_ATTACHMENT:
		return WEBGL_PLACE_DEPTH_STENCIL;
	default:
		break;
	}

	/* Not a point. */
	return -1;
}

/* Which colour a place is of (0 to WEBGL_COLOURS - 1), or -1 for a place of depth or stencil. */
static int
framebuffer_colour_index(
	unsigned place)
{
	/* The first colour keeps the first number. */
	if (place == WEBGL_PLACE_COLOR)
		return 0;
	if (place < WEBGL_PLACE_COLOR_1)
		return -1;

	/* Succeeded: one of those past it. */
	return (int)(place - WEBGL_PLACE_COLOR_1) + 1;
}

/* The place of a colour, 0 to WEBGL_COLOURS - 1. */
static unsigned
framebuffer_colour_place(
	unsigned colour)
{
	/* The first colour is apart from the rest. */
	if (colour == 0U)
		return WEBGL_PLACE_COLOR;

	/* Succeeded: one of the rest. */
	return WEBGL_PLACE_COLOR_1 + colour - 1U;
}

/* The framebuffer of the page's that is in use, for a call; reports when the drawing buffer is. */
static struct webgl_framebuffer *
framebuffer_in_use(
	struct webgl_context *context,
	const char *function)
{
	/* The drawing buffer takes no attachment. */
	if (context->bindings.framebuffer == NULL) {
		webgl_error(context, function, GL_INVALID_OPERATION, "no framebuffer is bound");
		return NULL;
	}

	/* Succeeded: the framebuffer. */
	return (struct webgl_framebuffer *)context->bindings.framebuffer;
}

/* Puts an object (or NULL) in a place of the framebuffer in use and gives OpenGL ES the same. */
static void
framebuffer_attach(
	struct webgl_framebuffer *framebuffer,
	unsigned place,
	struct webgl_object *object,
	GLenum face)
{
	struct webgl_attachment *attachment;
	unsigned *count;
	int colour;

	/* The new one is held before the old one is let go, so that the same one again keeps its name. */
	if (object != NULL) {
		webgl_object_retain(object);
		count = framebuffer_count(object);
		(*count)++;
	}
	attachment = &framebuffer->places[place];
	framebuffer_let_go(attachment);
	attachment->object = object;
	attachment->face = face;

	/* The note of which colours have something, which a draw reads. */
	colour = framebuffer_colour_index(place);
	if (colour >= 0 && object != NULL)
		framebuffer->coloured |= 1U << colour;
	else if (colour >= 0)
		framebuffer->coloured &= ~(1U << colour);

	framebuffer_apply(framebuffer, place);
}

/* Empties a place.  A deleted object that was in its last place gives back its name. */
static void
framebuffer_let_go(
	struct webgl_attachment *attachment)
{
	struct webgl_object *object;
	struct webgl_texture *texture;
	struct webgl_renderbuffer *renderbuffer;
	unsigned *count;

	/* An empty place. */
	object = attachment->object;
	if (object == NULL)
		return;
	attachment->object = NULL;
	attachment->face = 0U;

	/* One that the page deleted keeps its memory only while a place has it. */
	count = framebuffer_count(object);
	(*count)--;
	if (*count == 0U && object->deleted) {
		if (object->kind == WEBGL_TEXTURE) {
			texture = (struct webgl_texture *)object;
			texture->bytes = 0U;
		} else {
			renderbuffer = (struct webgl_renderbuffer *)object;
			renderbuffer->bytes = 0U;
		}
		webgl_object_name_queue(object);
	}
	webgl_object_drop(object);
}

/* The count of the places a texture or a renderbuffer is in. */
static unsigned *
framebuffer_count(
	struct webgl_object *object)
{
	struct webgl_texture *texture;
	struct webgl_renderbuffer *renderbuffer;

	/* A texture's. */
	if (object->kind == WEBGL_TEXTURE) {
		texture = (struct webgl_texture *)object;
		return &texture->attached;
	}
	renderbuffer = (struct webgl_renderbuffer *)object;

	/* Succeeded: a renderbuffer's. */
	return &renderbuffer->attached;
}

/*
 * Gives OpenGL ES what a changed place now has.  OpenGL ES has one depth and
 * one stencil point, both of which DEPTH_STENCIL writes, so all three of
 * those places are given again, and the one left after another went returns.
 */
static void
framebuffer_apply(
	const struct webgl_framebuffer *framebuffer,
	unsigned place)
{
	const struct webgl_attachment *places;
	GLenum point;
	int colour;

	/* A colour point alone. */
	places = framebuffer->places;
	colour = framebuffer_colour_index(place);
	if (colour >= 0) {
		point = GL_COLOR_ATTACHMENT0 + (GLenum)colour;
		if (places[place].object == NULL)
			glFramebufferRenderbuffer(GL_FRAMEBUFFER, point, GL_RENDERBUFFER, 0U);
		else
			framebuffer_give(&places[place], point);
		return;
	}

	/* Both points empty, then each place that has something. */
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, 0U);
	if (places[WEBGL_PLACE_DEPTH].object != NULL)
		framebuffer_give(&places[WEBGL_PLACE_DEPTH], GL_DEPTH_ATTACHMENT);
	if (places[WEBGL_PLACE_STENCIL].object != NULL)
		framebuffer_give(&places[WEBGL_PLACE_STENCIL], GL_STENCIL_ATTACHMENT);
	if (places[WEBGL_PLACE_DEPTH_STENCIL].object != NULL)
		framebuffer_give(&places[WEBGL_PLACE_DEPTH_STENCIL], GL_DEPTH_STENCIL_ATTACHMENT);
}

/* Gives OpenGL ES the draw buffers of the page's framebuffer in use. */
static void
framebuffer_buffers_give(
	const struct webgl_context *context,
	const struct webgl_framebuffer *framebuffer)
{
	GLenum buffers[WEBGL_COLOURS];
	unsigned index;

	/* Each draw buffer's own colour, or none. */
	for (index = 0U; index < context->colours; index++) {
		buffers[index] = GL_NONE;
		if ((framebuffer->drawn & (1U << index)) != 0U)
			buffers[index] = GL_COLOR_ATTACHMENT0 + index;
	}
	glDrawBuffers((GLsizei)context->colours, buffers);
}

/* Gives OpenGL ES the object of one place at a point. */
static void
framebuffer_give(
	const struct webgl_attachment *attachment,
	GLenum point)
{
	/* A texture's image of its face, or a renderbuffer. */
	if (attachment->object->kind == WEBGL_TEXTURE)
		glFramebufferTexture2D(GL_FRAMEBUFFER, point, attachment->face, attachment->object->name, 0);
	else
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, point, GL_RENDERBUFFER, attachment->object->name);
}

/* Whether a framebuffer of the page's is complete, by WebGL's rules in their order and then OpenGL ES's. */
static GLenum
framebuffer_status(
	const struct webgl_context *context,
	const struct webgl_framebuffer *framebuffer)
{
	GLsizei width;
	GLsizei height;
	GLsizei first_width;
	GLsizei first_height;
	GLenum status;
	unsigned place;
	unsigned depths;
	int any;
	int same;
	int image;
	int twice;

	/* Only one of the depth, stencil and depth-stencil places may have something. */
	depths = 0U;
	for (place = WEBGL_PLACE_DEPTH; place < WEBGL_PLACE_COLOR_1; place++) {
		if (framebuffer->places[place].object != NULL)
			depths++;
	}
	if (depths > 1U)
		return GL_FRAMEBUFFER_UNSUPPORTED;

	/* Each place that has something must have an image it may draw into, all of one size. */
	any = 0;
	same = 1;
	first_width = 0;
	first_height = 0;
	for (place = 0U; place < WEBGL_PLACES; place++) {
		if (framebuffer->places[place].object == NULL)
			continue;
		image = framebuffer_image(context, &framebuffer->places[place], place, &width, &height);
		if (!image)
			return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
		if (!any) {
			first_width = width;
			first_height = height;
			any = 1;
		} else if (width != first_width || height != first_height) {
			same = 0;
		}
	}
	if (!any)
		return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
	if (!same)
		return GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS;

	/* One image in two colour places is a combination nothing draws into. */
	twice = framebuffer_colour_twice(framebuffer);
	if (twice)
		return GL_FRAMEBUFFER_UNSUPPORTED;

	/* What the device cannot draw into, OpenGL ES knows. */
	status = glCheckFramebufferStatus(GL_FRAMEBUFFER);

	/* Succeeded: its answer. */
	return status;
}

/* Whether one image (of a texture's face and level, or a renderbuffer) is in two colour places. */
static int
framebuffer_colour_twice(
	const struct webgl_framebuffer *framebuffer)
{
	const struct webgl_attachment *first;
	const struct webgl_attachment *second;
	unsigned colour;
	unsigned other;

	/* Each colour that has something against each one after it. */
	for (colour = 0U; colour < WEBGL_COLOURS; colour++) {
		first = &framebuffer->places[framebuffer_colour_place(colour)];
		if (first->object == NULL)
			continue;
		for (other = colour + 1U; other < WEBGL_COLOURS; other++) {
			second = &framebuffer->places[framebuffer_colour_place(other)];
			if (second->object == first->object &&
			    second->face == first->face &&
			    second->level == first->level)
				return 1;
		}
	}

	/* Succeeded: each image once. */
	return 0;
}

/* Whether what is in a place has an image the place may draw into, and its size. */
static int
framebuffer_image(
	const struct webgl_context *context,
	const struct webgl_attachment *attachment,
	unsigned place,
	GLsizei *width,
	GLsizei *height)
{
	const struct webgl_texture *texture;
	const struct webgl_texture_level *level;
	const struct webgl_renderbuffer *renderbuffer;
	GLenum wanted;
	int colour;
	int cube;
	int fits;

	/* A texture of a format of the place; a face of a cube map needs all six alike. */
	if (attachment->object->kind == WEBGL_TEXTURE) {
		texture = (const struct webgl_texture *)attachment->object;
		level = webgl_texture_level_find(texture, attachment->face, attachment->level);
		if (level == NULL)
			return 0;
		fits = framebuffer_texture_fits(context, level, place);
		if (!fits)
			return 0;
		if (attachment->face != GL_TEXTURE_2D) {
			cube = framebuffer_cube_complete(texture);
			if (!cube)
				return 0;
		}
		*width = level->width;
		*height = level->height;
	} else {
		/* A renderbuffer of a format of the place. */
		renderbuffer = (const struct webgl_renderbuffer *)attachment->object;
		fits = 0;
		wanted = GL_DEPTH_STENCIL;
		if (place == WEBGL_PLACE_DEPTH)
			wanted = GL_DEPTH_COMPONENT16;
		if (place == WEBGL_PLACE_STENCIL)
			wanted = GL_STENCIL_INDEX8;
		colour = framebuffer_colour_index(place);
		if (colour < 0 && renderbuffer->format == wanted)
			fits = 1;
		if (colour >= 0 &&
		    (renderbuffer->format == GL_RGBA4 ||
		     renderbuffer->format == GL_RGB565 ||
		     renderbuffer->format == GL_RGB5_A1 ||
		     renderbuffer->format == GL_RGBA16F ||
		     renderbuffer->format == GL_RGBA32F))
			fits = 1;
		if (!fits)
			return 0;
		*width = renderbuffer->width;
		*height = renderbuffer->height;
	}

	/* An image of no pixels is none. */
	if (*width == 0 || *height == 0)
		return 0;

	/* Succeeded: it may be drawn into. */
	return 1;
}

/*
 * Whether a texture's level has a format its place takes: colour of RGB or
 * RGBA, of bytes or packed shorts, or of RGBA floats once the page asked to
 * draw into them; depth for the depth place and depth with stencil for the
 * depth and stencil place (WEBGL_depth_texture).  The stencil place takes no
 * texture.
 */
static int
framebuffer_texture_fits(
	const struct webgl_context *context,
	const struct webgl_texture_level *level,
	unsigned place)
{
	int colour;

	/* The depth places take their own format alone. */
	if (place == WEBGL_PLACE_DEPTH) {
		if (level->format != GL_DEPTH_COMPONENT)
			return 0;
		return 1;
	}
	if (place == WEBGL_PLACE_DEPTH_STENCIL) {
		if (level->format != GL_DEPTH_STENCIL)
			return 0;
		return 1;
	}
	colour = framebuffer_colour_index(place);
	if (colour < 0)
		return 0;

	/* Colour, and floats or half floats only once drawing into them is on. */
	if (level->format != GL_RGB && level->format != GL_RGBA)
		return 0;
	if (level->type == GL_FLOAT && (!context->color_float || level->format != GL_RGBA))
		return 0;
	if (level->type == GL_HALF_FLOAT_OES && (!context->color_half_float || level->format != GL_RGBA))
		return 0;

	/* Succeeded: a colour the place takes. */
	return 1;
}

/* The type what is in a filled place is kept in: GL_FLOAT, GL_HALF_FLOAT_OES, or GL_UNSIGNED_BYTE for every other. */
static GLenum
framebuffer_type(
	const struct webgl_attachment *attachment)
{
	const struct webgl_texture_level *level;
	const struct webgl_renderbuffer *renderbuffer;

	/* A texture's level says its own. */
	if (attachment->object->kind == WEBGL_TEXTURE) {
		level = webgl_texture_level_find((const struct webgl_texture *)attachment->object, attachment->face, attachment->level);
		if (level != NULL && (level->type == GL_FLOAT || level->type == GL_HALF_FLOAT_OES))
			return level->type;
		return GL_UNSIGNED_BYTE;
	}

	/* A renderbuffer's format says it. */
	renderbuffer = (const struct webgl_renderbuffer *)attachment->object;
	if (renderbuffer->format == GL_RGBA32F)
		return GL_FLOAT;
	if (renderbuffer->format == GL_RGBA16F)
		return GL_HALF_FLOAT_OES;

	/* Succeeded: bytes. */
	return GL_UNSIGNED_BYTE;
}

/* Whether level 0 of every face of a cube map is made, of one size, format and type. */
static int
framebuffer_cube_complete(
	const struct webgl_texture *texture)
{
	const struct webgl_texture_level *first;
	const struct webgl_texture_level *other;
	unsigned face;

	/* The first face, which the others must be like. */
	first = webgl_texture_level_find(texture, GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0);
	if (first == NULL)
		return 0;

	/* The other five. */
	for (face = 1U; face < WEBGL_FACES; face++) {
		other = webgl_texture_level_find(texture, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0);
		if (other == NULL ||
		    other->width != first->width ||
		    other->height != first->height ||
		    other->format != first->format ||
		    other->type != first->type)
			return 0;
	}

	/* Succeeded: the cube map is whole. */
	return 1;
}
