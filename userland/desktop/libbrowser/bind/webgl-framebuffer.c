/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations of WebGLRenderingContext on framebuffers and renderbuffers.
 * webgl-call.c converts the arguments; the layer (webgl/) checks them,
 * records the errors and keeps what is attached to each framebuffer.
 *
 * A renderbuffer's storage is outside the heap, so the heap is told of it
 * again after every call that may change it.
 */

#include "bind/webgl-internal.h"

#include <errno.h>

/* Which operation of this file a member is. */
enum webgl_framebuffer_operation {
	WEBGL_OP_BIND_FRAMEBUFFER,
	WEBGL_OP_BIND_RENDERBUFFER,
	WEBGL_OP_CHECK_STATUS,
	WEBGL_OP_CREATE_FRAMEBUFFER,
	WEBGL_OP_CREATE_RENDERBUFFER,
	WEBGL_OP_DELETE_FRAMEBUFFER,
	WEBGL_OP_DELETE_RENDERBUFFER,
	WEBGL_OP_FRAMEBUFFER_RENDERBUFFER,
	WEBGL_OP_FRAMEBUFFER_TEXTURE,
	WEBGL_OP_GET_ATTACHMENT,
	WEBGL_OP_GET_RENDERBUFFER_PARAMETER,
	WEBGL_OP_IS_FRAMEBUFFER,
	WEBGL_OP_IS_RENDERBUFFER,
	WEBGL_OP_RENDERBUFFER_STORAGE
};

static int webgl_framebuffer_run(struct webgl_call *call, vm_value *result);
static void webgl_framebuffer_left(int operation, vm_value *result);
static int webgl_framebuffer_answer(struct webgl_call *call, vm_value *result);
static void webgl_renderbuffer_weigh(const struct webgl_call *call);
static vm_value webgl_framebuffer_truth(int flag);

/* The operations of the framebuffers and the renderbuffers.  The table is constant for the life of the program. */
const struct webgl_method webgl_framebuffer_methods[] = {
	{ "bindFramebuffer", "eA", 0, WEBGL_OP_BIND_FRAMEBUFFER, webgl_framebuffer_run },
	{ "bindRenderbuffer", "eR", 0, WEBGL_OP_BIND_RENDERBUFFER, webgl_framebuffer_run },
	{ "checkFramebufferStatus", "e", 0, WEBGL_OP_CHECK_STATUS, webgl_framebuffer_run },
	{ "createFramebuffer", "", 0, WEBGL_OP_CREATE_FRAMEBUFFER, webgl_framebuffer_run },
	{ "createRenderbuffer", "", 0, WEBGL_OP_CREATE_RENDERBUFFER, webgl_framebuffer_run },
	{ "deleteFramebuffer", "A", 0, WEBGL_OP_DELETE_FRAMEBUFFER, webgl_framebuffer_run },
	{ "deleteRenderbuffer", "R", 0, WEBGL_OP_DELETE_RENDERBUFFER, webgl_framebuffer_run },
	{ "framebufferRenderbuffer", "eeeR", 0, WEBGL_OP_FRAMEBUFFER_RENDERBUFFER, webgl_framebuffer_run },
	{ "framebufferTexture2D", "eeeCi", 0, WEBGL_OP_FRAMEBUFFER_TEXTURE, webgl_framebuffer_run },
	{ "getFramebufferAttachmentParameter", "eee", 0, WEBGL_OP_GET_ATTACHMENT, webgl_framebuffer_run },
	{ "getRenderbufferParameter", "ee", 0, WEBGL_OP_GET_RENDERBUFFER_PARAMETER, webgl_framebuffer_run },
	{ "isFramebuffer", "A", 0, WEBGL_OP_IS_FRAMEBUFFER, webgl_framebuffer_run },
	{ "isRenderbuffer", "R", 0, WEBGL_OP_IS_RENDERBUFFER, webgl_framebuffer_run },
	{ "renderbufferStorage", "eeii", 0, WEBGL_OP_RENDERBUFFER_STORAGE, webgl_framebuffer_run },
	{ NULL, NULL, 0, 0, NULL }
};

/* Runs one operation of the framebuffers or the renderbuffers. */
static int
webgl_framebuffer_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_context *context;
	const union webgl_argument *argument;
	uint64_t bytes;
	GLenum complete;
	int status;
	int is_object;

	/* A context the page left does nothing, and answers as WebGL says of a lost one. */
	*result = VM_VALUE_UNDEFINED;
	context = call->context;
	argument = call->arguments;
	if (context == NULL) {
		webgl_framebuffer_left(call->operation, result);
		return 0;
	}

	/* One operation of the layer each; those that answer make the page's value after the layer is done. */
	switch (call->operation) {
	case WEBGL_OP_BIND_FRAMEBUFFER:
		webgl_bind_framebuffer(context, argument[0].number, argument[1].object);
		break;
	case WEBGL_OP_BIND_RENDERBUFFER:
		webgl_bind_renderbuffer(context, argument[0].number, argument[1].object);
		break;
	case WEBGL_OP_CHECK_STATUS:
		complete = webgl_check_framebuffer_status(context, argument[0].number);
		*result = vm_value_int32((int32_t)complete);
		break;
	case WEBGL_OP_CREATE_FRAMEBUFFER:
	case WEBGL_OP_CREATE_RENDERBUFFER:
	case WEBGL_OP_GET_ATTACHMENT:
	case WEBGL_OP_GET_RENDERBUFFER_PARAMETER:
		status = webgl_framebuffer_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_DELETE_FRAMEBUFFER:
		webgl_delete_framebuffer(context, argument[0].object);
		break;
	case WEBGL_OP_DELETE_RENDERBUFFER:
		webgl_delete_renderbuffer(context, argument[0].object);

		/* What is left of it, if a framebuffer keeps it, is what the heap is told of. */
		if (argument[0].object != NULL) {
			bytes = webgl_object_bytes(argument[0].object);
			bind_webgl_weigh(call->realm->heap, argument[0].object, (size_t)bytes);
		}
		break;
	case WEBGL_OP_FRAMEBUFFER_RENDERBUFFER:
		webgl_framebuffer_renderbuffer(context, argument[0].number, argument[1].number, argument[2].number, argument[3].object);
		break;
	case WEBGL_OP_FRAMEBUFFER_TEXTURE:
		webgl_framebuffer_texture_2d(context, argument[0].number, argument[1].number, argument[2].number, argument[3].object, argument[4].integer);
		break;
	case WEBGL_OP_IS_FRAMEBUFFER:
		is_object = webgl_is_framebuffer(context, argument[0].object);
		*result = webgl_framebuffer_truth(is_object);
		break;
	case WEBGL_OP_IS_RENDERBUFFER:
		is_object = webgl_is_renderbuffer(context, argument[0].object);
		*result = webgl_framebuffer_truth(is_object);
		break;
	case WEBGL_OP_RENDERBUFFER_STORAGE:
		webgl_renderbuffer_storage(context, argument[0].number, argument[1].number, argument[2].integer, argument[3].integer);
		webgl_renderbuffer_weigh(call);
		break;
	default:
		break;
	}

	/* Succeeded: the operation ran. */
	return 0;
}

/* What the members that answer give once the page left the context: null, false or FRAMEBUFFER_UNSUPPORTED. */
static void
webgl_framebuffer_left(
	int operation,
	vm_value *result)
{
	/* The kind of answer of each member that has one. */
	switch (operation) {
	case WEBGL_OP_CREATE_FRAMEBUFFER:
	case WEBGL_OP_CREATE_RENDERBUFFER:
	case WEBGL_OP_GET_ATTACHMENT:
	case WEBGL_OP_GET_RENDERBUFFER_PARAMETER:
		*result = VM_VALUE_NULL;
		break;
	case WEBGL_OP_IS_FRAMEBUFFER:
	case WEBGL_OP_IS_RENDERBUFFER:
		*result = VM_VALUE_FALSE;
		break;
	case WEBGL_OP_CHECK_STATUS:
		*result = vm_value_int32((int32_t)GL_FRAMEBUFFER_UNSUPPORTED);
		break;
	default:
		break;
	}
}

/* createFramebuffer, createRenderbuffer and the two queries: the layer is done before the page's value is made. */
static int
webgl_framebuffer_answer(
	struct webgl_call *call,
	vm_value *result)
{
	const union webgl_argument *argument;
	struct webgl_object *object;
	struct webgl_value value;
	int status;

	/* A new object, or null when the layer gives none; the wrapper takes its hold. */
	argument = call->arguments;
	if (call->operation == WEBGL_OP_CREATE_FRAMEBUFFER) {
		object = webgl_create_framebuffer(call->context);
		status = bind_webgl_wrap(call->realm, object, 1, result);
		return status;
	}
	if (call->operation == WEBGL_OP_CREATE_RENDERBUFFER) {
		object = webgl_create_renderbuffer(call->context);
		status = bind_webgl_wrap(call->realm, object, 1, result);
		return status;
	}

	/* The answer of a query. */
	if (call->operation == WEBGL_OP_GET_ATTACHMENT)
		webgl_get_framebuffer_attachment_parameter(call->context, argument[0].number, argument[1].number, argument[2].number, &value);
	else
		webgl_get_renderbuffer_parameter(call->context, argument[0].number, argument[1].number, &value);
	status = bind_webgl_value(call->realm, &value, result);

	/* Reports the value made, or why not. */
	return status;
}

/* Tells the heap the storage the bound renderbuffer has after renderbufferStorage.  The query of the binding records no error. */
static void
webgl_renderbuffer_weigh(
	const struct webgl_call *call)
{
	struct webgl_value value;
	struct webgl_object *renderbuffer;
	uint64_t bytes;

	/* The renderbuffer bound, when there is one. */
	webgl_get_parameter(call->context, GL_RENDERBUFFER_BINDING, &value);
	if (value.kind != WEBGL_VALUE_OBJECT)
		return;
	renderbuffer = value.as.object;

	/* What its storage takes now. */
	bytes = webgl_object_bytes(renderbuffer);
	bind_webgl_weigh(call->realm->heap, renderbuffer, (size_t)bytes);
}

/* The script's true or false. */
static vm_value
webgl_framebuffer_truth(
	int flag)
{
	if (flag)
		return VM_VALUE_TRUE;

	/* Succeeded: false. */
	return VM_VALUE_FALSE;
}
