/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of Media Source Extensions: what the prelude's MediaSource
 * and SourceBuffer ask of the host's stores (bind_host.mse).  A MediaSource
 * and a SourceBuffer are known to the host by the numbers it gave
 * (mseAttach, mseAdd); the natives pass them on and turn the host's
 * answers into numbers, arrays and the DOMExceptions a script sees.
 *
 * - mseAttach(element): the MediaSource's number, 0 when there is no host
 *   store or it refused.
 * - mseAdd(source, type): the SourceBuffer's number.
 * - mseRemove(source, buffer).
 * - mseAppend(source, buffer, data, offset, windowStart, windowEnd): the
 *   append's flags, or -1 for an append error (the stream's decode error).
 * - mseBuffered(source, buffer): an array of start and end numbers.
 * - mseDuration(source), mseSetDuration(source, value), mseEnd(source, error)
 *   (error -1: an ended stream goes on).
 * - mseErase(source, buffer, start, end): remove().
 * - mseReset(source, buffer, type): abort() (the type '') or changeType().
 * - mseLive(source, set, start, end): setLiveSeekableRange or
 *   clearLiveSeekableRange.
 */

#include "bind/internal.h"
#include "base/media-type.h"
#include "js/builtin.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <string.h>

/* A native of the table below: its name, the arguments it takes and its function. */
struct mse_native {
	const char *name;
	unsigned length;
	int (*function)(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
};

static int mse_native_attach(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_add(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_remove(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_append(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_buffered(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_duration(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_set_duration(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_end(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_erase(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_reset(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_live(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_native_full(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mse_calls(struct vm_realm *realm, const struct bind_mse_calls **calls);
static int mse_number_argument(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, double *number);
static int mse_id_argument(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, uint32_t *id);
static int mse_throw(struct vm_realm *realm, int error);
static int mse_type_kinds(struct vm_realm *realm, vm_value value, unsigned *kinds);

/*
 * The natives this file adds: the prelude's MediaSource and SourceBuffer
 * reach the host's stores only through these.  The table is constant and
 * lives as long as the program.
 */
static const struct mse_native mse_natives[] = {
	{ "mseAttach", 1, mse_native_attach },
	{ "mseAdd", 2, mse_native_add },
	{ "mseRemove", 2, mse_native_remove },
	{ "mseAppend", 6, mse_native_append },
	{ "mseBuffered", 2, mse_native_buffered },
	{ "mseDuration", 1, mse_native_duration },
	{ "mseSetDuration", 2, mse_native_set_duration },
	{ "mseEnd", 2, mse_native_end },
	{ "mseErase", 4, mse_native_erase },
	{ "mseReset", 3, mse_native_reset },
	{ "mseLive", 4, mse_native_live },
	{ "mseFull", 0, mse_native_full },
};

/*
 * Adds the natives of Media Source Extensions to the prelude's natives.
 *
 * Returns 0, or the error of making one of them.
 */
int
bind_mse_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	size_t index;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* Each native, made and put on the prelude's object by its name. */
	status = 0;
	for (index = 0; status == 0 && index < sizeof(mse_natives) / sizeof(mse_natives[0]); index++) {
		status = js_builtin_function(realm, mse_natives[index].name, mse_natives[index].length, mse_natives[index].function, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), mse_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}

	/* Reports why a native could not be added. */
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the prelude has the natives. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Finds the host's MediaSource stores of the realm's window.  Returns 0
 * with *calls, or EINVAL when the window has none.
 */
static int
mse_calls(
	struct vm_realm *realm,
	const struct bind_mse_calls **calls)
{
	struct bind_window *window;

	/* The window's host. */
	window = bind_window_of(realm);
	if (window->host.mse == NULL)
		return EINVAL;

	/* Succeeded: the host's calls. */
	*calls = window->host.mse;
	return 0;
}

/* Converts an argument to a number. */
static int
mse_number_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	double *number)
{
	int status;

	/* The script's value as a number (it may run the value's own conversion). */
	status = vm_to_number(realm, js_argument(args, count, index), number);
	if (status != 0)
		return status;

	/* Succeeded: the number. */
	return 0;
}

/* Converts an argument to an id (a whole number from 1 up to what 32 bits hold; one the host never gave is its to refuse). */
static int
mse_id_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	uint32_t *id)
{
	double number;
	int status;

	/* The number. */
	status = mse_number_argument(realm, args, count, index, &number);
	if (status != 0)
		return status;

	/* An id the host cannot have given is 0, which it refuses. */
	*id = 0;
	if (number >= 1.0 && number <= 4294967295.0)
		*id = (uint32_t)number;

	/* Succeeded: the id. */
	return 0;
}

/* Throws what a host's error means to a script: the memory's (as it is), a quota's, or an object in the wrong state. */
static int
mse_throw(
	struct vm_realm *realm,
	int error)
{
	int status;

	/* Memory ran out: the engine's error, not the page's. */
	if (error == ENOMEM)
		return ENOMEM;

	/* No room for what was appended or added. */
	if (error == ENOSPC) {
		status = bind_throw_dom(realm, "QuotaExceededError", "The SourceBuffer cannot take more data.");
		return status;
	}

	/* An id the host does not know, or an operation the object's state refuses. */
	status = bind_throw_dom(realm, "InvalidStateError", "The MediaSource or SourceBuffer cannot do this.");
	return status;
}

/*
 * Gives the kinds of a type (a value of a script) that Media Source
 * Extensions take, else throws NotSupportedError.  Returns 0 with *kinds,
 * or what a script's caller reports (ENOMEM, VM_THROWN).
 */
static int
mse_type_kinds(
	struct vm_realm *realm,
	vm_value value,
	unsigned *kinds)
{
	struct vm_string *type;
	struct wb_buffer bytes;
	unsigned answer;
	int error;
	int status;

	/* The type's bytes. */
	status = vm_to_string(realm, value, &type);
	if (status != 0)
		return status;

	/* As UTF-8. */
	wb_buffer_init(&bytes);
	status = vm_string_to_utf8(type, &bytes);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return status;
	}

	/* Only a type Media Source Extensions take, and the kinds it says. */
	answer = MEDIA_TYPE_NO;
	*kinds = 0;
	error = wb_media_type_check(wb_buffer_string(&bytes), bytes.length, MEDIA_TYPE_MSE, &answer, kinds);
	wb_buffer_release(&bytes);
	if (error != 0 || answer != MEDIA_TYPE_PROBABLY) {
		status = bind_throw_dom(realm, "NotSupportedError", "The type is not supported.");
		return status;
	}

	/* Succeeded: the type is taken. */
	return 0;
}

/* mseAttach(element): attaches a MediaSource to a media element; the result is its number, 0 when it could not be. */
static int
mse_native_attach(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	struct dom_node *node;
	struct dom_element *element;
	uint32_t source;
	int error;

	UNUSED_PARAMETER(this_value);

	/* Without a host's store nothing attaches. */
	*result = vm_value_int32(0);
	error = mse_calls(realm, &calls);
	if (error != 0)
		return 0;

	/* The media element the script's wrapper stands for. */
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return bind_throw_illegal(realm);
	element = (struct dom_element *)node;

	/* The host's store; one it refuses leaves the script with 0. */
	window = bind_window_of(realm);
	source = 0;
	error = calls->attach(window->host.context, element, &source);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;

	/* Succeeded: the MediaSource's number. */
	*result = vm_value_number((double)source);
	return 0;
}

/* mseAdd(source, type): adds a SourceBuffer for a media type; the result is its number. */
static int
mse_native_add(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	uint32_t source;
	uint32_t buffer;
	unsigned kinds;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store and the MediaSource's number. */
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;

	/* Only a type Media Source Extensions take, and the kinds it says. */
	status = mse_type_kinds(realm, js_argument(args, count, 1), &kinds);
	if (status != 0)
		return status;

	/* The host's store adds the SourceBuffer. */
	window = bind_window_of(realm);
	buffer = 0;
	error = calls->add(window->host.context, source, kinds, &buffer);
	if (error != 0)
		return mse_throw(realm, error);

	/* Succeeded: the SourceBuffer's number. */
	*result = vm_value_number((double)buffer);
	return 0;
}

/* mseRemove(source, buffer): removes a SourceBuffer from its MediaSource. */
static int
mse_native_remove(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	uint32_t source;
	uint32_t buffer;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store and the two numbers. */
	*result = VM_VALUE_UNDEFINED;
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;
	status = mse_id_argument(realm, args, count, 1, &buffer);
	if (status != 0)
		return status;

	/* The host's store removes it. */
	window = bind_window_of(realm);
	error = calls->remove(window->host.context, source, buffer);
	if (error != 0)
		return mse_throw(realm, error);

	/* Succeeded: the SourceBuffer is gone from the host. */
	return 0;
}

/* mseAppend(source, buffer, data, offset, windowStart, windowEnd): appends bytes; the result is the append's flags, or -1 for an append error. */
static int
mse_native_append(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_mse_append append;
	struct bind_window *window;
	unsigned char *bytes;
	size_t length;
	uint32_t source;
	uint32_t buffer;
	double number;
	int typed;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store and the two numbers. */
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;
	status = mse_id_argument(realm, args, count, 1, &buffer);
	if (status != 0)
		return status;

	/* What the SourceBuffer's attributes say (converted before the bytes are looked at: a conversion may run a script). */
	memset(&append, 0, sizeof(append));
	status = mse_number_argument(realm, args, count, 3, &number);
	if (status != 0)
		return status;
	append.timestamp_offset = number;
	status = mse_number_argument(realm, args, count, 4, &number);
	if (status != 0)
		return status;
	append.window_start = number;
	status = mse_number_argument(realm, args, count, 5, &number);
	if (status != 0)
		return status;
	append.window_end = number;

	/* The bytes: an ArrayBuffer or a view of one, and nothing else. */
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 2), &bytes, &length);
	if (!typed)
		return vm_throw_type_error(realm, "Failed to execute 'appendBuffer' on 'SourceBuffer': The provided value is not of type '(ArrayBuffer or ArrayBufferView)'.");

	/* The host's store takes the bytes. */
	window = bind_window_of(realm);
	error = calls->append(window->host.context, source, buffer, bytes, length, &append);

	/* An append error is the script's -1 (the host reset its parser). */
	if (error == EPROTO) {
		*result = vm_value_int32(-1);
		return 0;
	}

	/* Another refusal is an exception: no room, no memory, an object in the wrong state. */
	if (error != 0)
		return mse_throw(realm, error);

	/* Succeeded: the flags the append reported. */
	*result = vm_value_number((double)append.flags);
	return 0;
}

/* mseBuffered(source, buffer): the SourceBuffer's buffered ranges as an array of start and end numbers. */
static int
mse_native_buffered(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	vm_value array;
	struct wb_vector ranges;
	uint32_t source;
	uint32_t buffer;
	double edge;
	size_t index;
	int error;
	struct vm_object *made;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store and the two numbers. */
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;
	status = mse_id_argument(realm, args, count, 1, &buffer);
	if (status != 0)
		return status;

	/* The host's ranges. */
	window = bind_window_of(realm);
	wb_vector_init(&ranges, sizeof(double));
	error = calls->buffered(window->host.context, source, buffer, &ranges);
	if (error != 0) {
		wb_vector_release(&ranges);
		return mse_throw(realm, error);
	}

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &array);

	/* The array of them, the starts and the ends in turn. */
	status = bind_array_create(realm, &made);
	if (status == 0)
		array = vm_value_cell(made);
	for (index = 0; status == 0 && index < ranges.count; index++) {
		edge = *(double *)wb_vector_at(&ranges, index);
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)index), vm_value_number(edge), VM_PROPERTY_DEFAULT);
	}
	wb_vector_release(&ranges);
	if (status != 0)
		return status;

	/* Succeeded: the array. */
	*result = array;
	return 0;
}

/* mseDuration(source): the MediaSource's duration, in seconds. */
static int
mse_native_duration(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	uint32_t source;
	double duration;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store and the MediaSource's number. */
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;

	/* The host's duration. */
	window = bind_window_of(realm);
	duration = NAN;
	error = calls->duration(window->host.context, source, 0, &duration);
	if (error != 0)
		return mse_throw(realm, error);

	/* Succeeded: the duration. */
	*result = vm_value_number(duration);
	return 0;
}

/* mseSetDuration(source, value): sets the MediaSource's duration; the host refuses one below what is buffered. */
static int
mse_native_set_duration(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	uint32_t source;
	double duration;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store, the MediaSource's number and the duration. */
	*result = VM_VALUE_UNDEFINED;
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;
	status = mse_number_argument(realm, args, count, 1, &duration);
	if (status != 0)
		return status;

	/* The host sets it, or refuses. */
	window = bind_window_of(realm);
	error = calls->duration(window->host.context, source, 1, &duration);
	if (error != 0)
		return mse_throw(realm, error);

	/* Succeeded: the duration is set. */
	return 0;
}

/* mseEnd(source, error): ends the MediaSource's stream (error 0 none, 1 network, 2 decode). */
static int
mse_native_end(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	uint32_t source;
	double code;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store, the MediaSource's number and the kind of end. */
	*result = VM_VALUE_UNDEFINED;
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;
	status = mse_number_argument(realm, args, count, 1, &code);
	if (status != 0)
		return status;

	/* The host ends the stream. */
	window = bind_window_of(realm);
	error = calls->end(window->host.context, source, (int)code);
	if (error != 0)
		return mse_throw(realm, error);

	/* Succeeded: the stream is ended. */
	return 0;
}

/* mseErase(source, buffer, start, end): removes the frames of a time range of a SourceBuffer (end may be +Infinity). */
static int
mse_native_erase(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	uint32_t source;
	uint32_t buffer;
	double start;
	double end;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store, the numbers and the range. */
	*result = VM_VALUE_UNDEFINED;
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	if (calls->erase == NULL)
		return mse_throw(realm, EINVAL);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;
	status = mse_id_argument(realm, args, count, 1, &buffer);
	if (status != 0)
		return status;
	status = mse_number_argument(realm, args, count, 2, &start);
	if (status != 0)
		return status;
	status = mse_number_argument(realm, args, count, 3, &end);
	if (status != 0)
		return status;

	/* The host removes the frames, or refuses. */
	window = bind_window_of(realm);
	error = calls->erase(window->host.context, source, buffer, start, end);
	if (error != 0)
		return mse_throw(realm, error);

	/* Succeeded: the frames are removed. */
	return 0;
}

/* mseReset(source, buffer, type): resets a SourceBuffer's parser (abort() with the type '', changeType() with the new type). */
static int
mse_native_reset(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	struct vm_string *type;
	uint32_t source;
	uint32_t buffer;
	unsigned kinds;
	int change;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store and the numbers. */
	*result = VM_VALUE_UNDEFINED;
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	if (calls->reset == NULL)
		return mse_throw(realm, EINVAL);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;
	status = mse_id_argument(realm, args, count, 1, &buffer);
	if (status != 0)
		return status;

	/* The new type's text ('' for abort()). */
	status = vm_to_string(realm, js_argument(args, count, 2), &type);
	if (status != 0)
		return status;

	/* A new type has to be one that Media Source Extensions take, and says its kinds. */
	change = 0;
	if (type->length != 0U)
		change = 1;

	/* abort() says no kinds. */
	kinds = 0;
	if (change) {
		status = mse_type_kinds(realm, js_argument(args, count, 2), &kinds);
		if (status != 0)
			return status;
	}

	/* The host resets the parser, or refuses. */
	window = bind_window_of(realm);
	error = calls->reset(window->host.context, source, buffer, change, kinds);
	if (error != 0)
		return mse_throw(realm, error);

	/* Succeeded: the parser is reset. */
	return 0;
}

/* mseLive(source, set, start, end): sets (set 1) or clears (set 0) the MediaSource's live seekable range. */
static int
mse_native_live(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct bind_mse_calls *calls;
	struct bind_window *window;
	uint32_t source;
	double set;
	double start;
	double end;
	int error;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The host's store, the MediaSource's number and the range. */
	*result = VM_VALUE_UNDEFINED;
	error = mse_calls(realm, &calls);
	if (error != 0)
		return mse_throw(realm, error);
	if (calls->live == NULL)
		return mse_throw(realm, EINVAL);
	status = mse_id_argument(realm, args, count, 0, &source);
	if (status != 0)
		return status;
	status = mse_number_argument(realm, args, count, 1, &set);
	if (status != 0)
		return status;
	status = mse_number_argument(realm, args, count, 2, &start);
	if (status != 0)
		return status;
	status = mse_number_argument(realm, args, count, 3, &end);
	if (status != 0)
		return status;

	/* The host sets or clears the range, or refuses. */
	window = bind_window_of(realm);
	error = calls->live(window->host.context, source, set != 0.0, start, end);
	if (error != 0)
		return mse_throw(realm, error);

	/* Succeeded: the range is set or cleared. */
	return 0;
}

/*
 * mseFull(): throws the QuotaExceededError of a MediaSource that has as many
 * SourceBuffers as it may.  The interface is made only when this is thrown,
 * and a script cannot replace it.
 */
static int
mse_native_full(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The exception, which names the method that refused. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_throw_dom(realm, "QuotaExceededError",
	    "Failed to execute 'addSourceBuffer' on 'MediaSource': This MediaSource cannot hold another SourceBuffer.");
	return status;
}
