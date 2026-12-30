/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of the script group "web-audio" (bind/surface-js/web-audio.js),
 * which makes the interfaces of Web Audio over the engine's graph
 * (webaudio/).
 *
 * A script sees no handle: the group keeps each one in the record of the
 * object it belongs to.  A handle is a cell the collector finalizes, which
 * holds the context once and, for a node's handle, the node: a wrapper the
 * page lets go takes its node with it, as far as nothing else in the graph
 * keeps the node, and the graph goes with its last handle, whatever order
 * they are finalized in.  The natives only check what a handle is and give
 * the graph's answer back; what an argument is to be is the script's to say.
 */

/* This file holds its script values in registered slots only. */
#define VM_SLOT_API 1

#include "bind/internal.h"
#include "bind/surface.h"
#include "js/builtin.h"
#include "userland/desktop/portable.h"
#include "webaudio/context.h"
#include "webaudio/node.h"
#include "webaudio/param.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/* The kinds of nodes nodeOpen makes, as the script numbers them. */
#define WEB_AUDIO_NODE_GAIN		0U
#define WEB_AUDIO_NODE_CONSTANT		1U

/* The answers of the calls of the graph the script sorts its exceptions by. */
#define WEB_AUDIO_DONE			0
#define WEB_AUDIO_OUT_OF_RANGE		1
#define WEB_AUDIO_OTHER_GRAPH		2
#define WEB_AUDIO_NOT_CONNECTED		3

/* The answers of the calls of a parameter's schedule, as the script sorts them. */
#define WEB_AUDIO_CURVE_IN_THE_WAY	1
#define WEB_AUDIO_BAD_RANGE		2
#define WEB_AUDIO_BAD_NUMBER		3

/* The changes of a schedule paramEvent adds, as the script numbers them. */
#define WEB_AUDIO_EVENT_SET		0U
#define WEB_AUDIO_EVENT_LINEAR		1U
#define WEB_AUDIO_EVENT_EXPONENTIAL	2U
#define WEB_AUDIO_EVENT_TARGET		3U
#define WEB_AUDIO_EVENT_CANCEL		4U
#define WEB_AUDIO_EVENT_HOLD		5U

/* What paramInfo tells of a parameter, as the script numbers it. */
#define WEB_AUDIO_INFO_DEFAULT		0U
#define WEB_AUDIO_INFO_LEAST		1U
#define WEB_AUDIO_INFO_MOST		2U
#define WEB_AUDIO_INFO_EACH_FRAME	3U

/* What a handle is of. */
enum web_audio_handle_kind {
	WEB_AUDIO_HANDLE_CONTEXT,
	WEB_AUDIO_HANDLE_NODE
};

/*
 * A handle: what one record of the group holds of the engine's graph.  It
 * holds its context once and, for a node's handle, the node; it lets both go
 * when the collector finalizes it.
 */
struct web_audio_handle {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	int kind;			/* enum web_audio_handle_kind */
	struct webaudio_context *context;
	struct webaudio_node *node;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct web_audio_handle, cell) == offsetof(struct vm_native, cell),
	       "web_audio_handle cell matches vm_native");
_Static_assert(offsetof(struct web_audio_handle, native_object) == offsetof(struct vm_native, object),
	       "web_audio_handle native_object matches vm_native");
#endif

/*
 * The number given to the last node made in the process, which the graph
 * keeps as the node's tag.
 *
 * It only grows, by atomic additions, so that the news of a node that ended
 * is never taken for one of another node; 0 stands for no node.
 */
static uint32_t web_audio_tags;

#if VM_HEAP_NEW
static void web_audio_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void web_audio_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void web_audio_release(struct web_audio_handle *handle);
static int web_audio_wrap(struct vm_realm *realm, int kind, struct webaudio_context *context, struct webaudio_node *node, vm_value *result);
static int web_audio_of(struct vm_realm *realm, vm_value value, int kind, struct web_audio_handle **handle);
static int web_audio_number(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, double *number);
static uint32_t web_audio_port(double number);
static int web_audio_answer(int error, vm_value *result);
static int web_audio_param_answer(int error, vm_value *result);
static int web_audio_context_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_context_rate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_context_frame(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_context_number(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_context_destination(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_node_open(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_node_tag(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_node_channels(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_connect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_disconnect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_connect_param(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_disconnect_param(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_of(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, struct webaudio_param **param);
static int web_audio_param_read_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_write_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_rate(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_info(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_event(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_param_curve(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_single(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_event_target(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int web_audio_attached(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

#if VM_HEAP_NEW
/* The body class of a handle: a leaf, which holds no cell. */
static const struct vm_native_class web_audio_class = {
	{ "web-audio-handle", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	web_audio_finalize_native,
	NULL,
	0U
};
#else
/* The cell type of a handle: made old, a leaf, finalized when it goes. */
static const struct vm_cell_type web_audio_type = { "web-audio-handle", NULL, web_audio_finalize, VM_CELL_PRETENURE | VM_CELL_LEAF };
#endif

/* The natives of the group "web-audio". */
const struct bind_group_native bind_web_audio_natives[] = {
	{ "contextOpen", 2, web_audio_context_open },
	{ "contextRate", 1, web_audio_context_rate },
	{ "contextFrame", 1, web_audio_context_frame },
	{ "contextNumber", 1, web_audio_context_number },
	{ "contextDestination", 1, web_audio_context_destination },
	{ "nodeOpen", 2, web_audio_node_open },
	{ "nodeTag", 1, web_audio_node_tag },
	{ "nodeChannels", 4, web_audio_node_channels },
	{ "connect", 4, web_audio_connect },
	{ "disconnect", 4, web_audio_disconnect },
	{ "connectParam", 4, web_audio_connect_param },
	{ "disconnectParam", 4, web_audio_disconnect_param },
	{ "paramRead", 2, web_audio_param_read_value },
	{ "paramWrite", 3, web_audio_param_write_value },
	{ "paramRate", 3, web_audio_param_rate },
	{ "paramInfo", 3, web_audio_param_info },
	{ "paramEvent", 6, web_audio_param_event },
	{ "paramCurve", 5, web_audio_param_curve },
	{ "single", 1, web_audio_single },
	{ "eventTarget", 1, web_audio_event_target },
	{ "attached", 0, web_audio_attached },
	{ "support", 0, bind_scheduler_native_support },
	{ NULL, 0, NULL }
};

#if VM_HEAP_NEW
/* Lets go of what a collected handle holds. */
static void
web_audio_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	UNUSED_PARAMETER(heap);

	/* The handle is the body. */
	web_audio_release((struct web_audio_handle *)(void *)native);
}
#else
/* Lets go of what a collected handle holds. */
static void
web_audio_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	UNUSED_PARAMETER(heap);

	/* The handle is the cell. */
	web_audio_release((struct web_audio_handle *)cell);
}
#endif

/* Lets go of the node, which only the context's hold keeps the graph of alive for, and then of the context. */
static void
web_audio_release(
	struct web_audio_handle *handle)
{
	/* The destination is the graph's own; the graph refuses its release. */
	webaudio_node_release(handle->node);
	webaudio_context_release(handle->context);
}

/*
 * Makes the object that carries a new handle.  It takes over one hold of the
 * context and the node, which it lets go of itself when it fails.
 */
static int
web_audio_wrap(
	struct vm_realm *realm,
	int kind,
	struct webaudio_context *context,
	struct webaudio_node *node,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct vm_object *object;
	vm_value kept;
	size_t mark;
	int status;

	/* The object is read after the handle is made, so it is held in a slot. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &kept);

	/* The object, which has no prototype: the script alone holds it. */
	status = vm_object_new(realm->heap, NULL, &kept);
	if (status != 0) {
		webaudio_node_release(node);
		webaudio_context_release(context);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The handle; nothing collects between its making and the object holding it. */
#if VM_HEAP_NEW
	handle = (struct web_audio_handle *)(void *)vm_native_new(realm->heap, &web_audio_class, sizeof(*handle));
#else
	handle = vm_heap_alloc(realm->heap, &web_audio_type, sizeof(*handle));
#endif
	if (handle == NULL) {
		webaudio_node_release(node);
		webaudio_context_release(context);
		return vm_pin_return(realm->heap, mark, ENOMEM);
	}
	handle->kind = kind;
	handle->context = context;
	handle->node = node;

	/* The object carries the handle. */
	object = vm_object_of(kept);
	object->kind = VM_KIND_PLATFORM;
#if VM_HEAP_NEW
	vm_write(realm->heap, object, &object->internal, vm_value_cell(handle));
#else
	object->internal = vm_value_cell(handle);
	vm_heap_barrier(realm->heap, &object->cell, handle);
#endif

	/* Succeeded: the handle's object. */
	*result = kept;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Finds the handle of a kind that an object carries, throwing otherwise. */
static int
web_audio_of(
	struct vm_realm *realm,
	vm_value value,
	int kind,
	struct web_audio_handle **handle)
{
	struct web_audio_handle *found;
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* An object. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One the binding made. */
	object = vm_object_of(value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* One that carries a cell. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The cell is a handle of the kind asked for. */
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &web_audio_class.cell) {
#else
	if (cell->type != &web_audio_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}
	found = (struct web_audio_handle *)cell;
	if (found->kind != kind) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the handle. */
	*handle = found;
	return 0;
}

/* Reads an argument as a number; the script gives numbers, so nothing of the page runs. */
static int
web_audio_number(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	double *number)
{
	int status;

	/* The number. */
	status = vm_to_number(realm, js_argument(args, count, index), number);
	if (status != 0)
		return status;

	/* Succeeded: the number is read. */
	return 0;
}

/* Gives the graph's number of an input or an output: a negative one is every one, and one past them all stays past them. */
static uint32_t
web_audio_port(
	double number)
{
	/* Every output or input. */
	if (number < 0.0)
		return WEBAUDIO_ALL;

	/* A number that is as large as the mark for every one names nothing there is. */
	if (number >= (double)WEBAUDIO_ALL)
		return WEBAUDIO_ALL - 1U;

	/* Reports the number. */
	return (uint32_t)number;
}

/* Gives the script the answer of a call of the graph; a shortage of memory is the engine's to report. */
static int
web_audio_answer(
	int error,
	vm_value *result)
{
	/* Sorts the graph's errors into the numbers the script knows. */
	switch (error) {
	case 0:
		*result = vm_value_int32(WEB_AUDIO_DONE);
		break;
	case ERANGE:
		*result = vm_value_int32(WEB_AUDIO_OUT_OF_RANGE);
		break;
	case EINVAL:
		*result = vm_value_int32(WEB_AUDIO_OTHER_GRAPH);
		break;
	case ENOENT:
		*result = vm_value_int32(WEB_AUDIO_NOT_CONNECTED);
		break;
	default:
		return error;
	}

	/* Succeeded: the answer is given. */
	return 0;
}

/* Gives the script the answer of a call of a parameter's schedule; a shortage of memory is the engine's to report. */
static int
web_audio_param_answer(
	int error,
	vm_value *result)
{
	/* Sorts the schedule's errors into the numbers the script knows. */
	switch (error) {
	case 0:
		*result = vm_value_int32(WEB_AUDIO_DONE);
		break;
	case EBUSY:
		*result = vm_value_int32(WEB_AUDIO_CURVE_IN_THE_WAY);
		break;
	case ERANGE:
		*result = vm_value_int32(WEB_AUDIO_BAD_RANGE);
		break;
	case EINVAL:
		*result = vm_value_int32(WEB_AUDIO_BAD_NUMBER);
		break;
	default:
		return error;
	}

	/* Succeeded: the answer is given. */
	return 0;
}

/* contextOpen(rate, channels): a new context of a graph, and the handle of it. */
static int
web_audio_context_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_context *context;
	double rate;
	double channels;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The rate and the channels, which the script checked. */
	status = web_audio_number(realm, args, count, 0, &rate);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &channels);
	if (status != 0)
		return status;

	/* The context, held once, by the handle. */
	context = NULL;
	status = webaudio_context_create(rate, web_audio_port(channels), &context);
	if (status != 0)
		return status;
	status = web_audio_wrap(realm, WEB_AUDIO_HANDLE_CONTEXT, context, NULL, result);
	if (status != 0)
		return status;

	/* Succeeded: the context's handle. */
	return 0;
}

/* contextRate(context): the rate of the context's graph. */
static int
web_audio_context_rate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* Succeeded: its rate. */
	*result = vm_value_number(handle->context->rate);
	return 0;
}

/* contextFrame(context): the frames the context's graph has computed. */
static int
web_audio_context_frame(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	uint64_t frame;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* Succeeded: the frames. */
	frame = webaudio_graph_frame(handle->context->graph);
	*result = vm_value_number((double)frame);
	return 0;
}

/* contextNumber(context): the number the process gave the context. */
static int
web_audio_context_number(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* Succeeded: its number. */
	*result = vm_value_number((double)handle->context->number);
	return 0;
}

/* contextDestination(context): a handle of the node every sound of the context ends at. */
static int
web_audio_context_destination(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_context *context;
	struct webaudio_node *destination;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;

	/* A handle of the destination holds the context once more. */
	context = webaudio_context_keep(handle->context);
	destination = webaudio_graph_destination(context->graph);
	status = web_audio_wrap(realm, WEB_AUDIO_HANDLE_NODE, context, destination, result);
	if (status != 0)
		return status;

	/* Succeeded: the destination's handle. */
	return 0;
}

/* nodeOpen(context, kind): a new node of the context's graph, and its handle. */
static int
web_audio_node_open(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	struct webaudio_context *context;
	struct webaudio_node *node;
	const struct webaudio_kind *kind;
	double number;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The context's handle and the kind. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_CONTEXT, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &number);
	if (status != 0)
		return status;
	if (number == (double)WEB_AUDIO_NODE_GAIN) {
		kind = &webaudio_kind_gain;
	} else if (number == (double)WEB_AUDIO_NODE_CONSTANT) {
		kind = &webaudio_kind_constant;
	} else {
		return EINVAL;
	}

	/* The node, numbered before anything else can read its tag. */
	context = handle->context;
	node = NULL;
	status = webaudio_node_create(context->graph, kind, &node);
	if (status != 0)
		return status;
	node->tag = portable_atomic_add_fetch(&web_audio_tags, 1, PORTABLE_RELAXED);

	/* The handle holds the context once more, and the node. */
	context = webaudio_context_keep(context);
	status = web_audio_wrap(realm, WEB_AUDIO_HANDLE_NODE, context, node, result);
	if (status != 0)
		return status;

	/* Succeeded: the node's handle. */
	return 0;
}

/* nodeTag(node): the process's number of the node. */
static int
web_audio_node_tag(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;

	/* Succeeded: its tag. */
	*result = vm_value_number((double)handle->node->tag);
	return 0;
}

/* nodeChannels(node, count, mode, interpretation): sets how the node's inputs take channels. */
static int
web_audio_node_channels(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *handle;
	double channels;
	double mode;
	double how;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node's handle and the settings. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &channels);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &mode);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &how);
	if (status != 0)
		return status;

	/* The graph checks them. */
	status = webaudio_node_set_channels(handle->node, web_audio_port(channels), (enum webaudio_count_mode)web_audio_port(mode),
	    (enum webaudio_interpretation)web_audio_port(how));
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* connect(from, output, to, input): feeds an input of a node from an output of another. */
static int
web_audio_connect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *from;
	struct web_audio_handle *to;
	double output;
	double input;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The two nodes. */
	from = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &from);
	if (status != 0)
		return status;
	to = NULL;
	status = web_audio_of(realm, js_argument(args, count, 2), WEB_AUDIO_HANDLE_NODE, &to);
	if (status != 0)
		return status;

	/* The output and the input. */
	status = web_audio_number(realm, args, count, 1, &output);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &input);
	if (status != 0)
		return status;

	/* The graph checks them and connects. */
	status = webaudio_connect(from->node, web_audio_port(output), to->node, web_audio_port(input));
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* disconnect(from, output, to, input): drops what matches; -1 is every output or input, and a null node every destination. */
static int
web_audio_disconnect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *from;
	struct web_audio_handle *to;
	struct webaudio_node *target;
	vm_value given;
	double output;
	double input;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node connected from. */
	from = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &from);
	if (status != 0)
		return status;

	/* The node connected to, when one is named. */
	target = NULL;
	given = js_argument(args, count, 2);
	if (given != VM_VALUE_NULL) {
		to = NULL;
		status = web_audio_of(realm, given, WEB_AUDIO_HANDLE_NODE, &to);
		if (status != 0)
			return status;
		target = to->node;
	}

	/* The output and the input. */
	status = web_audio_number(realm, args, count, 1, &output);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &input);
	if (status != 0)
		return status;

	/* The graph drops what matches. */
	status = webaudio_disconnect(from->node, web_audio_port(output), target, web_audio_port(input));
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* connectParam(from, output, node, index): feeds a parameter of a node from an output of another. */
static int
web_audio_connect_param(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *from;
	struct webaudio_param *param;
	double output;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node connected from, the parameter and the output. */
	from = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &from);
	if (status != 0)
		return status;
	param = NULL;
	status = web_audio_param_of(realm, args, count, 2, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &output);
	if (status != 0)
		return status;

	/* The graph checks them and connects. */
	status = webaudio_param_connect(from->node, web_audio_port(output), param);
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* disconnectParam(from, output, node, index): drops the connections from an output, or every one, to a parameter. */
static int
web_audio_disconnect_param(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct web_audio_handle *from;
	struct webaudio_param *param;
	double output;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The node connected from, the parameter and the output. */
	from = NULL;
	status = web_audio_of(realm, js_argument(args, count, 0), WEB_AUDIO_HANDLE_NODE, &from);
	if (status != 0)
		return status;
	param = NULL;
	status = web_audio_param_of(realm, args, count, 2, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 1, &output);
	if (status != 0)
		return status;

	/* The graph drops what matches. */
	status = webaudio_param_disconnect(from->node, web_audio_port(output), param);
	status = web_audio_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* Finds the parameter the arguments from index on name: a node's handle and the parameter's place in its kind. */
static int
web_audio_param_of(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	struct webaudio_param **param)
{
	struct web_audio_handle *handle;
	struct webaudio_param *found;
	double place;
	int status;

	/* The node. */
	handle = NULL;
	status = web_audio_of(realm, js_argument(args, count, index), WEB_AUDIO_HANDLE_NODE, &handle);
	if (status != 0)
		return status;

	/* The place of the parameter. */
	status = web_audio_number(realm, args, count, index + 1U, &place);
	if (status != 0)
		return status;
	found = webaudio_node_param(handle->node, web_audio_port(place));
	if (found == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the parameter. */
	*param = found;
	return 0;
}

/* paramRead(node, index): the value a script reads of a parameter. */
static int
web_audio_param_read_value(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	float value;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;

	/* Succeeded: its value. */
	value = webaudio_param_read(param);
	*result = vm_value_number((double)value);
	return 0;
}

/* paramWrite(node, index, value): sets a parameter from the current time on. */
static int
web_audio_param_write_value(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	double value;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter and the value, which the script made a finite number. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &value);
	if (status != 0)
		return status;

	/* The value, from now on, unless a curve holds the parameter now. */
	status = webaudio_param_write(param, (float)value);
	status = web_audio_param_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* paramRate(node, index, eachFrame): a value for each frame, or one a quantum. */
static int
web_audio_param_rate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	double each_frame;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter and the rate asked for. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &each_frame);
	if (status != 0)
		return status;

	/* Succeeded: the parameter computes so from now on. */
	webaudio_param_set_rate(param, each_frame != 0.0);
	return 0;
}

/* paramInfo(node, index, what): a parameter's default, least or most value, or whether it has a value for each frame. */
static int
web_audio_param_info(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	double what;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter and what is asked of it. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &what);
	if (status != 0)
		return status;

	/* The fact asked for. */
	if (what == (double)WEB_AUDIO_INFO_DEFAULT) {
		*result = vm_value_number((double)param->info->value);
	} else if (what == (double)WEB_AUDIO_INFO_LEAST) {
		*result = vm_value_number((double)param->info->least);
	} else if (what == (double)WEB_AUDIO_INFO_MOST) {
		*result = vm_value_number((double)param->info->most);
	} else if (what == (double)WEB_AUDIO_INFO_EACH_FRAME) {
		*result = vm_value_boolean(param->info->each_frame);
	} else {
		return EINVAL;
	}

	/* Succeeded: the fact is given. */
	return 0;
}

/* paramEvent(node, index, kind, value, time, constant): adds a change to a parameter's schedule, or drops changes. */
static int
web_audio_param_event(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	double kind;
	double value;
	double time;
	double constant;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The parameter and the change, whose numbers the script checked. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 2, &kind);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &value);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 4, &time);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 5, &constant);
	if (status != 0)
		return status;

	/* The change of its kind. */
	if (kind == (double)WEB_AUDIO_EVENT_SET) {
		status = webaudio_param_set(param, (float)value, time);
	} else if (kind == (double)WEB_AUDIO_EVENT_LINEAR) {
		status = webaudio_param_linear(param, (float)value, time);
	} else if (kind == (double)WEB_AUDIO_EVENT_EXPONENTIAL) {
		status = webaudio_param_exponential(param, (float)value, time);
	} else if (kind == (double)WEB_AUDIO_EVENT_TARGET) {
		status = webaudio_param_target(param, (float)value, time, constant);
	} else if (kind == (double)WEB_AUDIO_EVENT_CANCEL) {
		status = webaudio_param_cancel(param, time);
	} else if (kind == (double)WEB_AUDIO_EVENT_HOLD) {
		status = webaudio_param_hold(param, time);
	} else {
		return EINVAL;
	}
	status = web_audio_param_answer(status, result);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* paramCurve(node, index, values, time, span): adds a curve of the script's list of floats to a parameter's schedule. */
static int
web_audio_param_curve(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webaudio_param *param;
	vm_value list;
	vm_value item;
	vm_key key;
	float *values;
	double number;
	double time;
	double span;
	uint32_t length;
	uint32_t index;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The list is read after calls that may collect. */
	list = js_argument(args, count, 2);
	vm_pin_argument(realm->heap, &list);
	vm_pin_local(realm->heap, &item);

	/* The parameter, the time and the span. */
	param = NULL;
	status = web_audio_param_of(realm, args, count, 0, &param);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 3, &time);
	if (status != 0)
		return status;
	status = web_audio_number(realm, args, count, 4, &span);
	if (status != 0)
		return status;

	/* The number of points of the list, which the script made. */
	key = vm_key_from_ascii(realm->heap, "length");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_property_get(realm, &list, key, &item);
	if (status != 0)
		return status;
	status = vm_to_number(realm, item, &number);
	if (status != 0)
		return status;
	if (number > (double)INT32_MAX)
		return ENOMEM;
	length = (uint32_t)number;

	/* The points, each a number the script made a float; the list has them as its own values. */
	values = calloc((size_t)length + 1U, sizeof(*values));
	if (values == NULL)
		return ENOMEM;
	for (index = 0; index < length; index++) {
		status = vm_property_get(realm, &list, vm_value_int32((int32_t)index), &item);
		if (status != 0)
			goto cleanup;
		status = vm_to_number(realm, item, &number);
		if (status != 0)
			goto cleanup;
		values[index] = (float)number;
	}

	/* The curve, of which the graph keeps a copy. */
	status = webaudio_param_curve(param, values, length, time, span);
	status = web_audio_param_answer(status, result);
cleanup:
	free(values);
	if (status != 0)
		return status;

	/* Succeeded: the answer. */
	return 0;
}

/* single(x): a number rounded to single precision, as a float of WebIDL is. */
static int
web_audio_single(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	double number;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* The number. */
	status = web_audio_number(realm, args, count, 0, &number);
	if (status != 0)
		return status;

	/* Succeeded: the number nearest to it that a float holds. */
	*result = vm_value_number((double)(float)number);
	return 0;
}

/* eventTarget(object): makes a new object of the group an event target. */
static int
web_audio_event_target(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value object;
	int is_object;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* An object the script has just made. */
	object = js_argument(args, count, 0);
	is_object = vm_value_is_object(object);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Its empty set of listeners. */
	status = bind_event_target_init(realm, vm_object_of(object));
	if (status != 0)
		return status;

	/* Succeeded: it is an event target. */
	return 0;
}

/* attached(): whether the window of the group's host still has its document. */
static int
web_audio_attached(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	int attached;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A window taken out of its document is detached. */
	window = bind_window_of(realm);
	attached = 0;
	if (window != NULL && !window->detached)
		attached = 1;

	/* Succeeded: the answer. */
	*result = vm_value_boolean(attached);
	return 0;
}
