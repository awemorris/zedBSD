/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations of WebGLRenderingContext on textures, and readPixels and the
 * copies of what is drawn to.  webgl-call.c converts the arguments and takes
 * the addresses of the views; the layer (webgl/) checks them, records the
 * errors and keeps the levels of each texture.
 *
 * A texture's levels are outside the heap, so the heap is told of them again
 * after every call that may change them: a page that fills textures and lets
 * them go brings the collection that frees them nearer.
 */

#include "bind/webgl-internal.h"

#include <GLES2/gl2ext.h>

#include <errno.h>
#include <math.h>
#include <string.h>

/* 2^31, past the range of a GLint; texParameterf takes a float. */
#define WEBGL_TEXTURE_INT_PAST	2147483648.0f

/* Which operation of this file a member is. */
enum webgl_texture_operation {
	WEBGL_OP_ACTIVE_TEXTURE,
	WEBGL_OP_BIND_TEXTURE,
	WEBGL_OP_COMPRESSED_IMAGE,
	WEBGL_OP_COMPRESSED_SUB_IMAGE,
	WEBGL_OP_COPY_IMAGE,
	WEBGL_OP_COPY_SUB_IMAGE,
	WEBGL_OP_CREATE_TEXTURE,
	WEBGL_OP_DELETE_TEXTURE,
	WEBGL_OP_GENERATE_MIPMAP,
	WEBGL_OP_GET_TEX_PARAMETER,
	WEBGL_OP_IS_TEXTURE,
	WEBGL_OP_READ_PIXELS,
	WEBGL_OP_TEX_IMAGE,
	WEBGL_OP_TEX_PARAMETER_F,
	WEBGL_OP_TEX_PARAMETER_I,
	WEBGL_OP_TEX_SUB_IMAGE
};

static int webgl_texture_run(struct webgl_call *call, vm_value *result);
static void webgl_texture_left(int operation, vm_value *result);
static int webgl_texture_answer(struct webgl_call *call, vm_value *result);
static int webgl_texture_image_give(struct webgl_call *call);
static int webgl_texture_sub_image_give(struct webgl_call *call);
static void webgl_texture_weigh(const struct webgl_call *call, GLenum target);
static GLint webgl_texture_real(GLfloat real);

/* The operations of the textures, readPixels and the copies.  The table is constant for the life of the program. */
const struct webgl_method webgl_texture_methods[] = {
	{ "activeTexture", "e", 0, WEBGL_OP_ACTIVE_TEXTURE, webgl_texture_run },
	{ "bindTexture", "eC", 0, WEBGL_OP_BIND_TEXTURE, webgl_texture_run },
	{ "compressedTexImage2D", "eieiiiV", 0, WEBGL_OP_COMPRESSED_IMAGE, webgl_texture_run },
	{ "compressedTexSubImage2D", "eiiiiieV", 0, WEBGL_OP_COMPRESSED_SUB_IMAGE, webgl_texture_run },
	{ "copyTexImage2D", "eieiiiii", WEBGL_READS, WEBGL_OP_COPY_IMAGE, webgl_texture_run },
	{ "copyTexSubImage2D", "eiiiiiii", WEBGL_READS, WEBGL_OP_COPY_SUB_IMAGE, webgl_texture_run },
	{ "createTexture", "", 0, WEBGL_OP_CREATE_TEXTURE, webgl_texture_run },
	{ "deleteTexture", "C", 0, WEBGL_OP_DELETE_TEXTURE, webgl_texture_run },
	{ "generateMipmap", "e", 0, WEBGL_OP_GENERATE_MIPMAP, webgl_texture_run },
	{ "getTexParameter", "ee", 0, WEBGL_OP_GET_TEX_PARAMETER, webgl_texture_run },
	{ "isTexture", "C", 0, WEBGL_OP_IS_TEXTURE, webgl_texture_run },
	{ "readPixels", "iiiieev", WEBGL_READS, WEBGL_OP_READ_PIXELS, webgl_texture_run },
	{ "texImage2D", "eiieeM|eiiiiieev", 0, WEBGL_OP_TEX_IMAGE, webgl_texture_run },
	{ "texParameterf", "eef", 0, WEBGL_OP_TEX_PARAMETER_F, webgl_texture_run },
	{ "texParameteri", "eei", 0, WEBGL_OP_TEX_PARAMETER_I, webgl_texture_run },
	{ "texSubImage2D", "eiiieeM|eiiiiieev", 0, WEBGL_OP_TEX_SUB_IMAGE, webgl_texture_run },
	{ NULL, NULL, 0, 0, NULL }
};

/* Runs one operation of the textures, readPixels or a copy. */
static int
webgl_texture_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_context *context;
	const union webgl_argument *argument;
	uint64_t bytes;
	GLint value;
	int status;
	int is_texture;

	/* A context the page left does nothing, and answers as WebGL says of a lost one. */
	*result = VM_VALUE_UNDEFINED;
	context = call->context;
	argument = call->arguments;
	if (context == NULL) {
		webgl_texture_left(call->operation, result);
		return 0;
	}

	/* One operation of the layer each; those that answer make the page's value after the layer is done. */
	switch (call->operation) {
	case WEBGL_OP_ACTIVE_TEXTURE:
		webgl_active_texture(context, argument[0].number);
		break;
	case WEBGL_OP_BIND_TEXTURE:
		webgl_bind_texture(context, argument[0].number, argument[1].object);
		break;
	case WEBGL_OP_COMPRESSED_IMAGE:
	case WEBGL_OP_COMPRESSED_SUB_IMAGE:
		webgl_compressed_refuse(context, call->name, argument[0].number);
		break;
	case WEBGL_OP_COPY_IMAGE:
		webgl_copy_tex_image_2d(context, argument[0].number, argument[1].integer, argument[2].number, argument[3].integer, argument[4].integer, argument[5].integer, argument[6].integer, argument[7].integer);
		webgl_texture_weigh(call, argument[0].number);
		break;
	case WEBGL_OP_COPY_SUB_IMAGE:
		webgl_copy_tex_sub_image_2d(context, argument[0].number, argument[1].integer, argument[2].integer, argument[3].integer, argument[4].integer, argument[5].integer, argument[6].integer, argument[7].integer);
		webgl_texture_weigh(call, argument[0].number);
		break;
	case WEBGL_OP_CREATE_TEXTURE:
	case WEBGL_OP_GET_TEX_PARAMETER:
		status = webgl_texture_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_DELETE_TEXTURE:
		webgl_delete_texture(context, argument[0].object);

		/* What is left of it, if a framebuffer keeps it, is what the heap is told of. */
		if (argument[0].object != NULL) {
			bytes = webgl_object_bytes(argument[0].object);
			bind_webgl_weigh(call->realm->heap, argument[0].object, (size_t)bytes);
		}
		break;
	case WEBGL_OP_GENERATE_MIPMAP:
		webgl_generate_mipmap(context, argument[0].number);
		webgl_texture_weigh(call, argument[0].number);
		break;
	case WEBGL_OP_IS_TEXTURE:
		is_texture = webgl_is_texture(context, argument[0].object);
		*result = VM_VALUE_FALSE;
		if (is_texture)
			*result = VM_VALUE_TRUE;
		break;
	case WEBGL_OP_READ_PIXELS:
		webgl_read_pixels(context, argument[0].integer, argument[1].integer, argument[2].integer, argument[3].integer, argument[4].number, argument[5].number, (void *)argument[6].bytes.data, argument[6].bytes.count, argument[6].bytes.element);
		break;
	case WEBGL_OP_TEX_IMAGE:
		status = webgl_texture_image_give(call);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_TEX_PARAMETER_F:
		/* The anisotropy is the one parameter a float keeps. */
		if (argument[1].number == GL_TEXTURE_MAX_ANISOTROPY_EXT) {
			webgl_tex_parameter_anisotropy(context, argument[0].number, argument[2].real);
			break;
		}
		value = webgl_texture_real(argument[2].real);
		webgl_tex_parameter(context, call->name, argument[0].number, argument[1].number, value);
		break;
	case WEBGL_OP_TEX_PARAMETER_I:
		if (argument[1].number == GL_TEXTURE_MAX_ANISOTROPY_EXT) {
			webgl_tex_parameter_anisotropy(context, argument[0].number, (GLfloat)argument[2].integer);
			break;
		}
		webgl_tex_parameter(context, call->name, argument[0].number, argument[1].number, argument[2].integer);
		break;
	case WEBGL_OP_TEX_SUB_IMAGE:
		status = webgl_texture_sub_image_give(call);
		if (status != 0)
			return status;
		break;
	default:
		break;
	}

	/* Succeeded: the operation ran. */
	return 0;
}

/* What the members that answer give once the page left the context: null or false. */
static void
webgl_texture_left(
	int operation,
	vm_value *result)
{
	/* The kind of answer of each member that has one. */
	switch (operation) {
	case WEBGL_OP_CREATE_TEXTURE:
	case WEBGL_OP_GET_TEX_PARAMETER:
		*result = VM_VALUE_NULL;
		break;
	case WEBGL_OP_IS_TEXTURE:
		*result = VM_VALUE_FALSE;
		break;
	default:
		break;
	}
}

/* createTexture and getTexParameter: the layer is done before the page's value is made. */
static int
webgl_texture_answer(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_object *texture;
	struct webgl_value value;
	GLfloat anisotropy;
	int answered;
	int status;

	/* A new texture, or null when the layer gives none; the wrapper takes its hold. */
	if (call->operation == WEBGL_OP_CREATE_TEXTURE) {
		texture = webgl_create_texture(call->context);
		status = bind_webgl_wrap(call->realm, texture, 1, result);
		return status;
	}

	/* The answer of a query; the anisotropy is a float, a refused question null. */
	if (call->arguments[1].number == GL_TEXTURE_MAX_ANISOTROPY_EXT) {
		memset(&value, 0, sizeof(value));
		anisotropy = 0.0f;
		answered = webgl_get_tex_parameter_anisotropy(call->context, call->arguments[0].number, &anisotropy);
		if (answered) {
			value.kind = WEBGL_VALUE_FLOAT;
			value.count = 1U;
			value.as.floats[0] = anisotropy;
		}
	} else {
		webgl_get_tex_parameter(call->context, call->arguments[0].number, call->arguments[1].number, &value);
	}
	status = bind_webgl_value(call->realm, &value, result);

	/* Reports the value made, or why not. */
	return status;
}

/* texImage2D with the page's view or its picture, then the heap is told. */
static int
webgl_texture_image_give(
	struct webgl_call *call)
{
	const union webgl_argument *argument;
	int status;

	/* The six arguments of the form with a picture, or the nine of the form with a view. */
	argument = call->arguments;
	if (call->form == 0U) {
		status = bind_webgl_picture_upload(call, 0);
		if (status != 0)
			return status;
	} else {
		webgl_tex_image_2d(call->context, argument[0].number, argument[1].integer, argument[2].integer, argument[3].integer, argument[4].integer, argument[5].integer, argument[6].number, argument[7].number, &argument[8].bytes);
	}
	webgl_texture_weigh(call, argument[0].number);

	/* Succeeded: the level was asked for. */
	return 0;
}

/* texSubImage2D with the page's view or its picture, then the heap is told. */
static int
webgl_texture_sub_image_give(
	struct webgl_call *call)
{
	const union webgl_argument *argument;
	int status;

	/* The seven arguments of the form with a picture, or the nine of the form with a view. */
	argument = call->arguments;
	if (call->form == 0U) {
		status = bind_webgl_picture_upload(call, 1);
		if (status != 0)
			return status;
	} else {
		webgl_tex_sub_image_2d(call->context, argument[0].number, argument[1].integer, argument[2].integer, argument[3].integer, argument[4].integer, argument[5].integer, argument[6].number, argument[7].number, &argument[8].bytes);
	}
	webgl_texture_weigh(call, argument[0].number);

	/* Succeeded: the rectangle was asked for. */
	return 0;
}

/* Tells the heap the bytes of the texture bound to a target, which may be a cube face.  The queries of a binding record no error. */
static void
webgl_texture_weigh(
	const struct webgl_call *call,
	GLenum target)
{
	struct webgl_value value;
	struct webgl_object *texture;
	uint64_t bytes;
	GLenum binding;

	/* The binding of the target; another target has no texture. */
	if (target == GL_TEXTURE_2D)
		binding = GL_TEXTURE_BINDING_2D;
	else if (target == GL_TEXTURE_CUBE_MAP)
		binding = GL_TEXTURE_BINDING_CUBE_MAP;
	else if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z)
		binding = GL_TEXTURE_BINDING_CUBE_MAP;
	else
		return;

	/* The texture bound, when there is one. */
	webgl_get_parameter(call->context, binding, &value);
	if (value.kind != WEBGL_VALUE_OBJECT)
		return;
	texture = value.as.object;

	/* What its levels take now. */
	bytes = webgl_object_bytes(texture);
	bind_webgl_weigh(call->realm->heap, texture, (size_t)bytes);
}

/* The enum a float of texParameterf stands for; 0, which is none, for one that no GLint holds. */
static GLint
webgl_texture_real(
	GLfloat real)
{
	int finite;

	/* Neither NaN nor a number past a GLint's range is cut to one. */
	finite = isfinite(real);
	if (!finite)
		return 0;
	if (real >= WEBGL_TEXTURE_INT_PAST || real < -WEBGL_TEXTURE_INT_PAST)
		return 0;

	/* Succeeded: cut toward 0. */
	return (GLint)real;
}
