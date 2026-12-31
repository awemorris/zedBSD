/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The members of the GPU object (navigator.gpu), the request of an adapter,
 * and the features of the WebGPU Shading Language.
 *
 * requestAdapter gives an adapter when the GPU reaches the core of WebGPU, a
 * compatibility request the same one, and null otherwise; a fallback adapter
 * is never given.  Every promise, also of a null, is settled in a task.  The
 * adapter's object is made when the request is, so that it waits with the
 * promise, and it takes the capabilities the answer carries.
 *
 * WGSLLanguageFeatures is a setlike of fixed names; it is made here, outside
 * the surface table, with the shape of the table's interfaces.
 */

#include "bind/webgpu-internal.h"

#include "js/builtin.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The options of a request that decide its answer. */
struct gpu_adapter_options {
	int core_level;		/* "core" or "compatibility" */
	int fallback;		/* forceFallbackAdapter */
};

/* The features of the language the GPU's shaders have, by the bits of a setlike's mask. */
static const char *const gpu_language_names[] = {
	"readonly_and_readwrite_storage_textures",
	"packed_4x8_integer_dot_product",
	"unrestricted_pointer_parameters",
	"pointer_composite_access"
};

/* How many names there are, and the mask that has them all. */
#define GPU_LANGUAGE_COUNT	4U
#define GPU_LANGUAGE_MASK	0xfU

static int gpu_options_read(struct vm_realm *realm, vm_value value, struct gpu_adapter_options *options);
static int gpu_adapter_request(struct bind_window *window, vm_value *result);
static int gpu_adapter_ask(struct gpu_record *record, uint64_t *number);
static const char *gpu_failure_line(int failure);
static int gpu_adapter_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static int gpu_adapter_none(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static int gpu_setlike_of(vm_value value, const char *const **names, uint32_t *count, uint32_t *mask);
static int gpu_setlike_list(struct vm_realm *realm, const char *const *names, uint32_t count, uint32_t mask, int pairs, vm_value *result);
static int gpu_setlike_size(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int gpu_setlike_has(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int gpu_setlike_for_each(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int gpu_setlike_values(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int gpu_setlike_entries(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * GPU.requestAdapter(options): a promise of an adapter or null.
 */
int
gpu_request_adapter(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_adapter_options options;
	struct gpu_body *body;
	struct bind_window *window;
	vm_value asked;
	int status;

	/* A this that is no GPU rejects, as a failed argument does. */
	body = gpu_body_of(this_value, GPU_OBJECT_GPU);
	if (body == NULL) {
		status = bind_throw_illegal(realm);
		return gpu_rejected_thrown(realm, status, result);
	}

	/* The options, whose getters may run script. */
	asked = VM_VALUE_UNDEFINED;
	if (count != 0U)
		asked = args[0];
	status = gpu_options_read(realm, asked, &options);
	if (status != 0)
		return gpu_rejected_thrown(realm, status, result);

	/* A GPU of a window that went waits for ever. */
	window = body->window;
	if (window == NULL || window->detached) {
		status = vm_promise_create(realm, NULL, result);
		return status;
	}

	/* A level that is not one, or a fallback adapter, is answered null. */
	if (!options.core_level || options.fallback) {
		status = gpu_wait_add(window->realm, NULL, 0U, VM_VALUE_UNDEFINED, gpu_adapter_none, result);
		return status;
	}

	/* The GPU's answer. */
	status = gpu_adapter_request(window, result);
	if (status != 0)
		return status;

	/* Succeeded: the promise waits. */
	return 0;
}

/*
 * GPU.getPreferredCanvasFormat(): the format the canvas is composited from.
 */
int
gpu_preferred_format(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a GPU has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_GPU);
	if (body == NULL)
		return bind_throw_illegal(realm);

	/* BGRA, which the shared images are made in. */
	status = bind_string(realm, "bgra8unorm", result);
	if (status != 0)
		return status;

	/* Succeeded: the format's name. */
	return 0;
}

/*
 * GPU.wgslLanguageFeatures: the same set each time.
 */
int
gpu_language_features(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_body *body;
	struct gpu_body *made_body;
	vm_value made;
	vm_value gpu;
	size_t mark;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a GPU has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_GPU);
	if (body == NULL)
		return bind_throw_illegal(realm);

	/* The set made before. */
	if (body->parts[GPU_OBJECT_LANGUAGE] != VM_VALUE_UNDEFINED) {
		*result = body->parts[GPU_OBJECT_LANGUAGE];
		return 0;
	}

	/* A new one, which the GPU keeps. */
	mark = vm_pin_enter(realm->heap);
	gpu = this_value;
	vm_pin_argument(realm->heap, &gpu);
	status = gpu_body_make(realm, GPU_OBJECT_LANGUAGE, NULL, NULL, &made_body, &made);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_write(realm->heap, &body->cell, &body->parts[GPU_OBJECT_LANGUAGE], made);
	*result = made;

	/* Succeeded: the set. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Asks a new run for the adapter of a wait whose run failed; 1 when the wait
 * now waits for it, 0 when there is none to ask.
 */
int
gpu_adapter_retry(
	struct gpu_window *held,
	struct gpu_wait *wait)
{
	struct gpu_record *record;
	struct gpu_body *body;
	uint64_t number;
	int failure;
	int error;

	/* A record that may still give one, with a run. */
	error = gpu_record_of_window(held->window, &record, &failure);
	if (error != 0 || record == NULL || record->stale || record->run == NULL || record == wait->record)
		return 0;
	error = gpu_adapter_ask(record, &number);
	if (error != 0)
		return 0;

	/* The adapter's object is the new record's. */
	body = gpu_body_of(wait->subject, GPU_OBJECT_ADAPTER);
	if (body != NULL)
		gpu_body_move(body, record);
	wait->record = record;
	wait->number = number;
	wait->retried = 1U;

	/* Succeeded: the wait waits for the new run. */
	return 1;
}

/*
 * Makes WGSLLanguageFeatures, the interface of the language's features, on the
 * window's global object, and keeps its prototype.  0, ENOMEM or VM_THROWN.
 */
int
gpu_language_install(
	struct bind_window *window,
	struct gpu_window *held)
{
	static const struct {
		const char *name;
		unsigned length;
		vm_native native;
	} operations[] = {
		{ "has", 1U, gpu_setlike_has },
		{ "forEach", 1U, gpu_setlike_for_each },
		{ "values", 0U, gpu_setlike_values },
		{ "entries", 0U, gpu_setlike_entries }
	};
	struct vm_realm *realm;
	struct vm_function *function;
	struct vm_property property;
	vm_value prototype;
	vm_value constructor;
	vm_value values;
	vm_value label;
	vm_value key;
	size_t mark;
	size_t index;
	int found;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	prototype = VM_VALUE_UNDEFINED;
	constructor = VM_VALUE_UNDEFINED;
	values = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &constructor);
	vm_pin_local(realm->heap, &values);

	/* The prototype and the interface object, which no call and no new makes anything of. */
	prototype = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (prototype == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	error = js_builtin_function(realm, "WGSLLanguageFeatures", 0U, bind_illegal_constructor, bind_illegal_constructor, &function);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	constructor = vm_value_cell(function);
	error = js_builtin_value(realm, vm_object_of(constructor), "prototype", prototype, 0);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The set's members: its size, its operations, keys and the iteration being values. */
	error = js_builtin_accessor_flags(realm, vm_object_of(prototype), "size", gpu_setlike_size, NULL, VM_PROPERTY_ENUMERABLE | VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	for (index = 0; index < sizeof(operations) / sizeof(operations[0]); index++) {
		error = bind_define_operation(realm, vm_object_of(prototype), operations[index].name, operations[index].length, operations[index].native);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
	}
	key = vm_key_from_ascii(realm->heap, "values");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	found = vm_object_get_own_ordinary(vm_object_of(prototype), key, &property);
	if (found <= 0)
		return vm_pin_return(realm->heap, mark, EINVAL);
	values = *property.value;
	error = js_builtin_value(realm, vm_object_of(prototype), "keys", values, JS_BUILTIN_METHOD | VM_PROPERTY_ENUMERABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	key = vm_symbol_key(realm, VM_SYMBOL_ITERATOR);
	error = vm_object_define(realm->heap, vm_object_of(prototype), key, values, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Its constructor and its class label, as the table's interfaces have them. */
	error = js_builtin_value(realm, vm_object_of(prototype), "constructor", constructor, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	label = vm_key_from_ascii(realm->heap, "WGSLLanguageFeatures");
	if (label == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	key = vm_symbol_key(realm, VM_SYMBOL_TO_STRING_TAG);
	error = vm_object_define(realm->heap, vm_object_of(prototype), key, label, VM_PROPERTY_CONFIGURABLE);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The global name, and the window keeps the prototype for the sets. */
	error = js_builtin_value(realm, realm->global, "WGSLLanguageFeatures", constructor, JS_BUILTIN_METHOD);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	held->language_prototype = prototype;

	/* Succeeded: the interface is made. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Reads GPURequestAdapterOptions, its members in the order WebIDL converts
 * them.  0, ENOMEM or VM_THROWN.
 */
static int
gpu_options_read(
	struct vm_realm *realm,
	vm_value value,
	struct gpu_adapter_options *options)
{
	struct vm_string *string;
	vm_value kept;
	vm_value member;
	size_t mark;
	int core;
	int compatibility;
	int low;
	int high;
	int present;
	int is_object;
	int status;

	/* The defaults, which are all an absent dictionary says. */
	options->core_level = 1;
	options->fallback = 0;
	if (value == VM_VALUE_UNDEFINED || value == VM_VALUE_NULL)
		return 0;
	is_object = vm_value_is_object(value);
	if (!is_object)
		return vm_throw_type_error(realm, "Failed to execute 'requestAdapter' on 'GPU': The provided value is not of type 'GPURequestAdapterOptions'.");

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept = value;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_local(realm->heap, &member);

	/* featureLevel: any string, of which two are levels. */
	status = bind_get_option(realm, kept, "featureLevel", &present, &member);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		status = bind_to_string(realm, member, &string);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		core = vm_string_equal_ascii(string, "core");
		compatibility = vm_string_equal_ascii(string, "compatibility");
		options->core_level = core || compatibility;
	}

	/* forceFallbackAdapter. */
	status = bind_get_option(realm, kept, "forceFallbackAdapter", &present, &member);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		options->fallback = vm_to_boolean(member);

	/* powerPreference: an enum, whose value the choice of the one GPU does not use. */
	status = bind_get_option(realm, kept, "powerPreference", &present, &member);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		status = bind_to_string(realm, member, &string);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		low = vm_string_equal_ascii(string, "low-power");
		high = vm_string_equal_ascii(string, "high-performance");
		if (!low && !high) {
			status = vm_throw_type_error(realm, "Failed to execute 'requestAdapter' on 'GPU': The provided value is not a valid enum value of type GPUPowerPreference.");
			return vm_pin_return(realm->heap, mark, status);
		}
	}

	/* xrCompatible is read as a member of the dictionary, and there is no XR. */
	status = bind_get_option(realm, kept, "xrCompatible", &present, &member);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the options are read. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Asks the window's run for an adapter, or answers null and says why. */
static int
gpu_adapter_request(
	struct bind_window *window,
	vm_value *result)
{
	struct gpu_record *record;
	struct gpu_body *body;
	struct vm_realm *realm;
	vm_value subject;
	uint64_t number;
	size_t mark;
	int failure;
	int error;

	/* The record of the window's page and origin. */
	realm = window->realm;
	error = gpu_record_of_window(window, &record, &failure);
	if (error != 0)
		return error;

	/* None to ask: null, and the reason once. */
	if (record == NULL || record->stale || record->run == NULL) {
		if (failure != 0)
			gpu_record_explain(window, record, gpu_failure_line(failure));
		error = gpu_wait_add(realm, NULL, 0U, VM_VALUE_UNDEFINED, gpu_adapter_none, result);
		return error;
	}

	/* The adapter's object, which waits with the promise. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &subject);
	error = gpu_body_make(realm, GPU_OBJECT_ADAPTER, record, NULL, &body, &subject);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* The command, and the wait for its answer. */
	error = gpu_adapter_ask(record, &number);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);
	error = gpu_wait_add(realm, record, number, subject, gpu_adapter_settle, result);

	/* Reports whether the promise waits. */
	return vm_pin_return(realm->heap, mark, error);
}

/* Queues requestAdapter on a record's client, which sends it at once; 0 or ENOMEM. */
static int
gpu_adapter_ask(
	struct gpu_record *record,
	uint64_t *number)
{
	struct webgpu_command_adapter command;
	int error;

	/* The promise the reply names. */
	memset(&command, 0, sizeof(command));
	command.promise = webgpu_client_promise(record->client, WEBGPU_REPLY_ADAPTER);
	if (command.promise == 0U)
		return ENOMEM;
	error = webgpu_client_put(record->client, WEBGPU_OP_ADAPTER, &command, sizeof(command), NULL, 0U);
	if (error != 0) {
		webgpu_client_settle(record->client, command.promise);
		return ENOMEM;
	}

	/* Succeeded: the number to wait for. */
	*number = command.promise;
	return 0;
}

/* The console's line for why there is no run. */
static const char *
gpu_failure_line(
	int failure)
{
	/* Each way webgpu_run_open and gpu_share_process refuse. */
	switch (failure) {
	case ENOTSUP:
		return "WebGPU: no adapter: the view gives the page no GPU";
	case EPERM:
		return "WebGPU: no adapter: the site's GPU work is refused until its page is loaded again";
	case EBUSY:
		return "WebGPU: no adapter: too many GPU sessions are open";
	default:
		break;
	}
	return "WebGPU: no adapter: the GPU could not be opened";
}

/* Resolves a request with the adapter the answer is of, or null. */
static int
gpu_adapter_settle(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	const struct webgpu_capabilities *capabilities;
	struct gpu_body *body;
	struct bind_window *window;
	int error;

	/* The adapter's object, and the window that asked. */
	body = gpu_body_of(subject, GPU_OBJECT_ADAPTER);
	window = bind_window_of(realm);

	/* A GPU that could not be opened, or one that does not reach core WebGPU, gives null. */
	capabilities = NULL;
	if (event != NULL && event->error == WEBGPU_ERROR_NONE)
		capabilities = event->data;
	if (body == NULL || capabilities == NULL) {
		gpu_record_explain(window, body == NULL ? NULL : body->record, "WebGPU: no adapter: the GPU could not be opened");
		error = vm_promise_resolve(realm, promise, VM_VALUE_NULL);
		return error;
	}
	if ((capabilities->features & WEBGPU_FEATURE_CORE) == 0U) {
		gpu_record_explain(window, body->record, "WebGPU: no adapter: the GPU does not reach core WebGPU");
		error = vm_promise_resolve(realm, promise, VM_VALUE_NULL);
		return error;
	}

	/* The adapter keeps what the GPU can do. */
	body->own = event->data;
	event->data = NULL;
	error = vm_promise_resolve(realm, promise, subject);
	if (error != 0)
		return error;

	/* Succeeded: the request has its adapter. */
	return 0;
}

/* Resolves a request answered null without asking the GPU. */
static int
gpu_adapter_none(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	int error;

	UNUSED_PARAMETER(event);
	UNUSED_PARAMETER(subject);

	/* Null. */
	error = vm_promise_resolve(realm, promise, VM_VALUE_NULL);
	if (error != 0)
		return error;

	/* Succeeded: the request is answered. */
	return 0;
}

/* Gives the names of a setlike object of WebGPU; 0 when the value is none. */
static int
gpu_setlike_of(
	vm_value value,
	const char *const **names,
	uint32_t *count,
	uint32_t *mask)
{
	const struct gpu_body *body;

	/* The features of the language. */
	body = gpu_body_of(value, GPU_OBJECT_LANGUAGE);
	if (body == NULL)
		return 0;
	*names = gpu_language_names;
	*count = GPU_LANGUAGE_COUNT;
	*mask = GPU_LANGUAGE_MASK;

	/* Succeeded: a setlike. */
	return 1;
}

/* Makes an array of a setlike's names, or of pairs of each with itself, and gives its iterator. */
static int
gpu_setlike_list(
	struct vm_realm *realm,
	const char *const *names,
	uint32_t count,
	uint32_t mask,
	int pairs,
	vm_value *result)
{
	vm_value list;
	vm_value string;
	vm_value pair;
	vm_value element;
	uint32_t index;
	int32_t place;
	size_t mark;
	int error;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	list = VM_VALUE_UNDEFINED;
	string = VM_VALUE_UNDEFINED;
	pair = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &string);
	vm_pin_local(realm->heap, &pair);
	list = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (list == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* One element for each name the mask has, in the table's order. */
	place = 0;
	for (index = 0U; index < count; index++) {
		if ((mask & (1U << index)) == 0U)
			continue;
		error = bind_string(realm, names[index], &string);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		element = string;
		if (pairs) {
			pair = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
			if (pair == VM_VALUE_EMPTY)
				return vm_pin_return(realm->heap, mark, ENOMEM);
			error = vm_object_define(realm->heap, vm_object_of(pair), vm_value_int32(0), string, VM_PROPERTY_DEFAULT);
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
			error = vm_object_define(realm->heap, vm_object_of(pair), vm_value_int32(1), string, VM_PROPERTY_DEFAULT);
			if (error != 0)
				return vm_pin_return(realm->heap, mark, error);
			element = pair;
		}
		error = vm_object_define(realm->heap, vm_object_of(list), vm_value_int32(place), element, VM_PROPERTY_DEFAULT);
		if (error != 0)
			return vm_pin_return(realm->heap, mark, error);
		place++;
	}

	/* The iterator over the list, which holds it. */
	error = js_iterator_create(realm, JS_ITERATOR_ARRAY, list, JS_ITERATE_VALUES, result);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, error);

	/* Succeeded: the caller has the iterator. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* The size of a setlike. */
static int
gpu_setlike_size(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const char *const *names;
	uint32_t names_count;
	uint32_t mask;
	uint32_t index;
	uint32_t size;
	int found;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a set has it. */
	found = gpu_setlike_of(this_value, &names, &names_count, &mask);
	if (!found)
		return bind_throw_illegal(realm);

	/* The bits of the mask. */
	size = 0U;
	for (index = 0U; index < names_count; index++) {
		if ((mask & (1U << index)) != 0U)
			size++;
	}
	*result = vm_value_number((double)size);

	/* Succeeded: the size. */
	return 0;
}

/* Tells whether a setlike has a name. */
static int
gpu_setlike_has(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const char *const *names;
	struct vm_string *string;
	uint32_t names_count;
	uint32_t mask;
	uint32_t index;
	int found;
	int equal;
	int status;

	/* Only a set has it, and it asks for a name. */
	found = gpu_setlike_of(this_value, &names, &names_count, &mask);
	if (!found)
		return bind_throw_illegal(realm);
	if (count == 0U)
		return vm_throw_type_error(realm, "Failed to execute 'has': 1 argument required, but only 0 present.");
	status = bind_to_string(realm, args[0], &string);
	if (status != 0)
		return status;

	/* Among the names the mask has. */
	*result = VM_VALUE_FALSE;
	for (index = 0U; index < names_count; index++) {
		if ((mask & (1U << index)) == 0U)
			continue;
		equal = vm_string_equal_ascii(string, names[index]);
		if (equal)
			*result = VM_VALUE_TRUE;
	}

	/* Succeeded: whether it has it. */
	return 0;
}

/* Calls a function with each name of a setlike, as the name and its key, and the set. */
static int
gpu_setlike_for_each(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const char *const *names;
	vm_value arguments[3];
	vm_value callback;
	vm_value receiver;
	vm_value ignored;
	uint32_t names_count;
	uint32_t mask;
	uint32_t index;
	size_t mark;
	int callable;
	int found;
	int status;

	/* Only a set has it, and it takes a function. */
	found = gpu_setlike_of(this_value, &names, &names_count, &mask);
	if (!found)
		return bind_throw_illegal(realm);
	callable = count != 0U && vm_value_is_callable(args[0]);
	if (!callable)
		return vm_throw_type_error(realm, "Failed to execute 'forEach': parameter 1 is not of type 'Function'.");

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	callback = args[0];
	receiver = VM_VALUE_UNDEFINED;
	if (count > 1U)
		receiver = args[1];
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	arguments[2] = this_value;
	vm_pin_argument(realm->heap, &callback);
	vm_pin_argument(realm->heap, &receiver);
	vm_pin_local_values(realm->heap, arguments, 3U);

	/* Each name in turn. */
	for (index = 0U; index < names_count; index++) {
		if ((mask & (1U << index)) == 0U)
			continue;
		status = bind_string(realm, names[index], &arguments[0]);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		arguments[1] = arguments[0];
		status = vm_call(realm, callback, receiver, arguments, 3U, &ignored);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: every name was given. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* An iterator of the names of a setlike (values, keys and the iteration). */
static int
gpu_setlike_values(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const char *const *names;
	uint32_t names_count;
	uint32_t mask;
	int found;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a set has it. */
	found = gpu_setlike_of(this_value, &names, &names_count, &mask);
	if (!found)
		return bind_throw_illegal(realm);
	status = gpu_setlike_list(realm, names, names_count, mask, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the iterator. */
	return 0;
}

/* An iterator of the pairs of a setlike. */
static int
gpu_setlike_entries(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const char *const *names;
	uint32_t names_count;
	uint32_t mask;
	int found;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a set has it. */
	found = gpu_setlike_of(this_value, &names, &names_count, &mask);
	if (!found)
		return bind_throw_illegal(realm);
	status = gpu_setlike_list(realm, names, names_count, mask, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the iterator. */
	return 0;
}
