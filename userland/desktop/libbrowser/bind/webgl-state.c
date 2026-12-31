/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations of WebGLRenderingContext that set the context's state, clear
 * the drawing buffer, and ask for a parameter.  webgl-call.c converts the
 * arguments; the layer (webgl/) checks them and records the errors, which are
 * not checked again here.
 */

#include "bind/webgl-internal.h"

#include <errno.h>

/* Which operation of this file a member is. */
enum webgl_state_operation {
	WEBGL_STATE_BLEND_COLOR,
	WEBGL_STATE_BLEND_EQUATION,
	WEBGL_STATE_BLEND_EQUATION_SEPARATE,
	WEBGL_STATE_BLEND_FUNC,
	WEBGL_STATE_BLEND_FUNC_SEPARATE,
	WEBGL_STATE_CLEAR,
	WEBGL_STATE_CLEAR_COLOR,
	WEBGL_STATE_CLEAR_DEPTH,
	WEBGL_STATE_CLEAR_STENCIL,
	WEBGL_STATE_COLOR_MASK,
	WEBGL_STATE_CULL_FACE,
	WEBGL_STATE_DEPTH_FUNC,
	WEBGL_STATE_DEPTH_MASK,
	WEBGL_STATE_DEPTH_RANGE,
	WEBGL_STATE_DISABLE,
	WEBGL_STATE_ENABLE,
	WEBGL_STATE_FINISH,
	WEBGL_STATE_FLUSH,
	WEBGL_STATE_FRONT_FACE,
	WEBGL_STATE_GET_PARAMETER,
	WEBGL_STATE_HINT,
	WEBGL_STATE_IS_ENABLED,
	WEBGL_STATE_LINE_WIDTH,
	WEBGL_STATE_PIXEL_STOREI,
	WEBGL_STATE_POLYGON_OFFSET,
	WEBGL_STATE_SAMPLE_COVERAGE,
	WEBGL_STATE_SCISSOR,
	WEBGL_STATE_STENCIL_FUNC,
	WEBGL_STATE_STENCIL_FUNC_SEPARATE,
	WEBGL_STATE_STENCIL_MASK,
	WEBGL_STATE_STENCIL_MASK_SEPARATE,
	WEBGL_STATE_STENCIL_OP,
	WEBGL_STATE_STENCIL_OP_SEPARATE,
	WEBGL_STATE_VIEWPORT
};

static int webgl_state_run(struct webgl_call *call, vm_value *result);

/* The operations of the context's state and getParameter.  The table is constant for the life of the program. */
const struct webgl_method webgl_state_methods[] = {
	{ "blendColor", "ffff", 0, WEBGL_STATE_BLEND_COLOR, webgl_state_run },
	{ "blendEquation", "e", 0, WEBGL_STATE_BLEND_EQUATION, webgl_state_run },
	{ "blendEquationSeparate", "ee", 0, WEBGL_STATE_BLEND_EQUATION_SEPARATE, webgl_state_run },
	{ "blendFunc", "ee", 0, WEBGL_STATE_BLEND_FUNC, webgl_state_run },
	{ "blendFuncSeparate", "eeee", 0, WEBGL_STATE_BLEND_FUNC_SEPARATE, webgl_state_run },
	{ "clear", "e", 1, WEBGL_STATE_CLEAR, webgl_state_run },
	{ "clearColor", "ffff", 0, WEBGL_STATE_CLEAR_COLOR, webgl_state_run },
	{ "clearDepth", "f", 0, WEBGL_STATE_CLEAR_DEPTH, webgl_state_run },
	{ "clearStencil", "i", 0, WEBGL_STATE_CLEAR_STENCIL, webgl_state_run },
	{ "colorMask", "bbbb", 0, WEBGL_STATE_COLOR_MASK, webgl_state_run },
	{ "cullFace", "e", 0, WEBGL_STATE_CULL_FACE, webgl_state_run },
	{ "depthFunc", "e", 0, WEBGL_STATE_DEPTH_FUNC, webgl_state_run },
	{ "depthMask", "b", 0, WEBGL_STATE_DEPTH_MASK, webgl_state_run },
	{ "depthRange", "ff", 0, WEBGL_STATE_DEPTH_RANGE, webgl_state_run },
	{ "disable", "e", 0, WEBGL_STATE_DISABLE, webgl_state_run },
	{ "enable", "e", 0, WEBGL_STATE_ENABLE, webgl_state_run },
	{ "finish", "", 0, WEBGL_STATE_FINISH, webgl_state_run },
	{ "flush", "", 0, WEBGL_STATE_FLUSH, webgl_state_run },
	{ "frontFace", "e", 0, WEBGL_STATE_FRONT_FACE, webgl_state_run },
	{ "getParameter", "e", 0, WEBGL_STATE_GET_PARAMETER, webgl_state_run },
	{ "hint", "ee", 0, WEBGL_STATE_HINT, webgl_state_run },
	{ "isEnabled", "e", 0, WEBGL_STATE_IS_ENABLED, webgl_state_run },
	{ "lineWidth", "f", 0, WEBGL_STATE_LINE_WIDTH, webgl_state_run },
	{ "pixelStorei", "ei", 0, WEBGL_STATE_PIXEL_STOREI, webgl_state_run },
	{ "polygonOffset", "ff", 0, WEBGL_STATE_POLYGON_OFFSET, webgl_state_run },
	{ "sampleCoverage", "fb", 0, WEBGL_STATE_SAMPLE_COVERAGE, webgl_state_run },
	{ "scissor", "iiii", 0, WEBGL_STATE_SCISSOR, webgl_state_run },
	{ "stencilFunc", "eie", 0, WEBGL_STATE_STENCIL_FUNC, webgl_state_run },
	{ "stencilFuncSeparate", "eeie", 0, WEBGL_STATE_STENCIL_FUNC_SEPARATE, webgl_state_run },
	{ "stencilMask", "e", 0, WEBGL_STATE_STENCIL_MASK, webgl_state_run },
	{ "stencilMaskSeparate", "ee", 0, WEBGL_STATE_STENCIL_MASK_SEPARATE, webgl_state_run },
	{ "stencilOp", "eee", 0, WEBGL_STATE_STENCIL_OP, webgl_state_run },
	{ "stencilOpSeparate", "eeee", 0, WEBGL_STATE_STENCIL_OP_SEPARATE, webgl_state_run },
	{ "viewport", "iiii", 0, WEBGL_STATE_VIEWPORT, webgl_state_run },
	{ NULL, NULL, 0, 0, NULL }
};

/* Runs one operation of the state: nothing once the page left the context, and null or false for the two that answer. */
static int
webgl_state_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_context *context;
	const union webgl_argument *argument;
	struct webgl_value value;
	int enabled;
	int status;

	/* A context the page left does nothing; a query of it gives null, and nothing of it is on. */
	*result = VM_VALUE_UNDEFINED;
	context = call->context;
	argument = call->arguments;
	if (context == NULL) {
		if (call->operation == WEBGL_STATE_GET_PARAMETER)
			*result = VM_VALUE_NULL;
		if (call->operation == WEBGL_STATE_IS_ENABLED)
			*result = VM_VALUE_FALSE;
		return 0;
	}

	/* One operation of the layer each; finish and flush have none, as the pictures wait for their work when they are presented. */
	switch (call->operation) {
	case WEBGL_STATE_BLEND_COLOR:
		webgl_blend_color(context, argument[0].real, argument[1].real, argument[2].real, argument[3].real);
		break;
	case WEBGL_STATE_BLEND_EQUATION:
		webgl_blend_equation(context, argument[0].number);
		break;
	case WEBGL_STATE_BLEND_EQUATION_SEPARATE:
		webgl_blend_equation_separate(context, argument[0].number, argument[1].number);
		break;
	case WEBGL_STATE_BLEND_FUNC:
		webgl_blend_func(context, argument[0].number, argument[1].number);
		break;
	case WEBGL_STATE_BLEND_FUNC_SEPARATE:
		webgl_blend_func_separate(context, argument[0].number, argument[1].number, argument[2].number, argument[3].number);
		break;
	case WEBGL_STATE_CLEAR:
		webgl_clear(context, argument[0].number);
		break;
	case WEBGL_STATE_CLEAR_COLOR:
		webgl_clear_color(context, argument[0].real, argument[1].real, argument[2].real, argument[3].real);
		break;
	case WEBGL_STATE_CLEAR_DEPTH:
		webgl_clear_depth(context, argument[0].real);
		break;
	case WEBGL_STATE_CLEAR_STENCIL:
		webgl_clear_stencil(context, argument[0].integer);
		break;
	case WEBGL_STATE_COLOR_MASK:
		webgl_color_mask(context, argument[0].flag, argument[1].flag, argument[2].flag, argument[3].flag);
		break;
	case WEBGL_STATE_CULL_FACE:
		webgl_cull_face(context, argument[0].number);
		break;
	case WEBGL_STATE_DEPTH_FUNC:
		webgl_depth_func(context, argument[0].number);
		break;
	case WEBGL_STATE_DEPTH_MASK:
		webgl_depth_mask(context, argument[0].flag);
		break;
	case WEBGL_STATE_DEPTH_RANGE:
		webgl_depth_range(context, argument[0].real, argument[1].real);
		break;
	case WEBGL_STATE_DISABLE:
		webgl_disable(context, argument[0].number);
		break;
	case WEBGL_STATE_ENABLE:
		webgl_enable(context, argument[0].number);
		break;
	case WEBGL_STATE_FRONT_FACE:
		webgl_front_face(context, argument[0].number);
		break;
	case WEBGL_STATE_GET_PARAMETER:
		webgl_get_parameter(context, argument[0].number, &value);
		if (value.kind == WEBGL_VALUE_OBJECT && value.as.object != NULL && value.as.object->kind == WEBGL_VERTEX_ARRAY)
			status = bind_webgl_wrap_vertex_array(call, value.as.object, 0, result);
		else
			status = bind_webgl_value(call->realm, &value, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_STATE_HINT:
		webgl_hint(context, argument[0].number, argument[1].number);
		break;
	case WEBGL_STATE_IS_ENABLED:
		enabled = webgl_is_enabled(context, argument[0].number);
		*result = VM_VALUE_FALSE;
		if (enabled)
			*result = VM_VALUE_TRUE;
		break;
	case WEBGL_STATE_LINE_WIDTH:
		webgl_line_width(context, argument[0].real);
		break;
	case WEBGL_STATE_PIXEL_STOREI:
		webgl_pixel_storei(context, argument[0].number, argument[1].integer);
		break;
	case WEBGL_STATE_POLYGON_OFFSET:
		webgl_polygon_offset(context, argument[0].real, argument[1].real);
		break;
	case WEBGL_STATE_SAMPLE_COVERAGE:
		webgl_sample_coverage(context, argument[0].real, argument[1].flag);
		break;
	case WEBGL_STATE_SCISSOR:
		webgl_scissor(context, argument[0].integer, argument[1].integer, argument[2].integer, argument[3].integer);
		break;
	case WEBGL_STATE_STENCIL_FUNC:
		webgl_stencil_func(context, argument[0].number, argument[1].integer, argument[2].number);
		break;
	case WEBGL_STATE_STENCIL_FUNC_SEPARATE:
		webgl_stencil_func_separate(context, argument[0].number, argument[1].number, argument[2].integer, argument[3].number);
		break;
	case WEBGL_STATE_STENCIL_MASK:
		webgl_stencil_mask(context, argument[0].number);
		break;
	case WEBGL_STATE_STENCIL_MASK_SEPARATE:
		webgl_stencil_mask_separate(context, argument[0].number, argument[1].number);
		break;
	case WEBGL_STATE_STENCIL_OP:
		webgl_stencil_op(context, argument[0].number, argument[1].number, argument[2].number);
		break;
	case WEBGL_STATE_STENCIL_OP_SEPARATE:
		webgl_stencil_op_separate(context, argument[0].number, argument[1].number, argument[2].number, argument[3].number);
		break;
	case WEBGL_STATE_VIEWPORT:
		webgl_viewport(context, argument[0].integer, argument[1].integer, argument[2].integer, argument[3].integer);
		break;
	default:
		break;
	}

	/* Succeeded: the operation ran. */
	return 0;
}
