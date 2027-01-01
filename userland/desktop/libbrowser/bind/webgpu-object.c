/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bodies behind the objects of WebGPU.
 *
 * A page's object is a script object with a body that never moves.  A body of
 * a record is on the record's list from its making; at its end it takes itself
 * off and leaves its handle (a buffer's, with its page side) on the record's
 * dead lists, which the page's thread releases in bind_webgpu_process.  A body whose window went is a husk: it has
 * no record and no handle, and its end touches no list.
 *
 * A device is an EventTarget, so its body is the payload of its listeners
 * instead of tied to its object; gpu_body_of looks at both.  A device's
 * body keeps its own object in its device slot, for the objects made of it.
 */

#include "bind/webgpu-internal.h"

#include "bind/surface.h"

#include <assert.h>
#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if VM_HEAP_NEW
_Static_assert(offsetof(struct gpu_body, cell) == offsetof(struct vm_native, cell), "gpu_body cell matches vm_native");
_Static_assert(offsetof(struct gpu_body, native_object) == offsetof(struct vm_native, object), "gpu_body native_object matches vm_native");
#endif

/* The interface of each kind, by enum gpu_object_kind, constant for the life of the program. */
static const char *const gpu_kind_names[GPU_OBJECT_KINDS] = {
	"GPU",
	"WGSLLanguageFeatures",
	"GPUAdapter",
	"GPUAdapterInfo",
	"GPUSupportedFeatures",
	"GPUSupportedLimits",
	"GPUDevice",
	"GPUQueue",
	"GPUDeviceLostInfo",
	"GPUBuffer",
	"GPUError",
	"GPUShaderModule",
	"GPUCompilationInfo",
	"GPUCompilationMessage",
	"GPUBindGroupLayout",
	"GPUPipelineLayout",
	"GPUBindGroup",
	"GPUComputePipeline",
	"GPUCommandEncoder",
	"GPUComputePassEncoder",
	"GPUCommandBuffer",
	"GPUTexture",
	"GPUTextureView"
};

/* What ends the C values of each kind, by enum gpu_object_kind; NULL for a kind that keeps none. */
static void (*const gpu_kind_ends[GPU_OBJECT_KINDS])(void *own) = {
	NULL,		/* GPU */
	NULL,		/* WGSLLanguageFeatures */
	free,		/* struct gpu_adapter */
	NULL,		/* GPUAdapterInfo */
	free,		/* the mask of GPUSupportedFeatures */
	free,		/* struct webgpu_limits */
	free,		/* struct gpu_device */
	NULL,		/* GPUQueue */
	free,		/* struct gpu_lost */
	free,		/* struct gpu_buffer_values */
	NULL,		/* GPUError */
	NULL,		/* GPUShaderModule */
	NULL,		/* GPUCompilationInfo */
	free,		/* struct gpu_compilation_message */
	NULL,		/* GPUBindGroupLayout */
	NULL,		/* GPUPipelineLayout */
	NULL,		/* GPUBindGroup */
	NULL,		/* GPUComputePipeline */
	NULL,		/* GPUCommandEncoder */
	NULL,		/* GPUComputePassEncoder */
	NULL,		/* GPUCommandBuffer */
	free,		/* struct gpu_texture_own */
	NULL		/* GPUTextureView */
};

static void gpu_body_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void gpu_body_end(struct vm_heap *heap, struct gpu_body *body);
#if VM_HEAP_NEW
static void gpu_body_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void gpu_body_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static int gpu_prototype_of(struct vm_realm *realm, enum gpu_object_kind kind, vm_value *prototype);
static void gpu_body_link(struct gpu_body *body, struct gpu_record *record);

#if VM_HEAP_NEW
/* The shared native body class of every object of WebGPU. */
static const struct vm_native_class gpu_body_class = {
	{ "webgpu-object", gpu_body_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	gpu_body_finalize_native,
	NULL,
	0U
};
#else
/* The cell type of every object of WebGPU: made old and never moved, as the records' lists keep its address. */
static const struct vm_cell_type gpu_body_type = { "webgpu-object", gpu_body_trace, gpu_body_finalize, VM_CELL_PRETENURE };
#endif

/*
 * Makes an object of a kind, with the handle of the record it is of (both may
 * be NULL for an object of no run); the body takes the handle.  0, ENOMEM or
 * VM_THROWN.
 */
int
gpu_body_make(
	struct vm_realm *realm,
	enum gpu_object_kind kind,
	struct gpu_record *record,
	struct webgpu_object *handle,
	struct gpu_body **made,
	vm_value *result)
{
	return gpu_body_make_of(realm, kind, VM_VALUE_UNDEFINED, record, handle, made, result);
}

/*
 * As gpu_body_make, with the prototype of the object, as new of an interface
 * or of a class that extends it asks; undefined is the kind's own.
 */
int
gpu_body_make_of(
	struct vm_realm *realm,
	enum gpu_object_kind kind,
	vm_value chosen,
	struct gpu_record *record,
	struct webgpu_object *handle,
	struct gpu_body **made,
	vm_value *result)
{
	struct bind_window *window;
	struct gpu_body *body;
	struct bind_listeners *listeners;
	struct vm_object *carrier;
	vm_value prototype;
	vm_value object;
	size_t mark;
	size_t index;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	prototype = VM_VALUE_UNDEFINED;
	object = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &prototype);
	vm_pin_local(realm->heap, &object);

	/* The script object, of the prototype asked for or of the interface's. */
	prototype = chosen;
	if (prototype == VM_VALUE_UNDEFINED) {
		status = gpu_prototype_of(realm, kind, &prototype);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	object = vm_value_cell(vm_object_create(realm->heap, vm_object_of(prototype)));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* A device is an EventTarget first, whose listeners are to keep its body. */
	if (kind == GPU_OBJECT_DEVICE) {
		status = bind_event_target_init(realm, vm_object_of(object));
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The body; nothing collects between its making and the object holding it. */
#if VM_HEAP_NEW
	body = (struct gpu_body *)(void *)vm_native_new(realm->heap, &gpu_body_class, sizeof(*body));
#else
	body = vm_heap_alloc(realm->heap, &gpu_body_type, sizeof(*body));
#endif
	if (body == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	window = bind_window_of(realm);
	if (window->detached || (record == NULL && kind != GPU_OBJECT_GPU))
		window = NULL;
	body->kind = kind;
	body->record = NULL;
	body->record_number = 0U;
	body->window = window;
	body->next = NULL;
	body->previous = NULL;
	body->handle = handle;
	body->device = VM_VALUE_UNDEFINED;
	for (index = 0; index < GPU_BODY_PARTS; index++)
		body->parts[index] = VM_VALUE_UNDEFINED;
	body->label = VM_VALUE_UNDEFINED;
	body->own = NULL;
	carrier = vm_object_of(object);
	if (kind == GPU_OBJECT_DEVICE) {
		listeners = (struct bind_listeners *)vm_value_as_cell(carrier->internal);
		listeners->payload = &body->cell;
		vm_heap_barrier(realm->heap, &listeners->cell, body);
		vm_write(realm->heap, &body->cell, &body->device, object);
#if !VM_HEAP_NEW
		body->native_object = object;
		vm_heap_barrier(realm->heap, &body->cell, carrier);
#endif
	} else {
		carrier->kind = VM_KIND_PLATFORM;
#if VM_HEAP_NEW
		vm_native_tie(realm->heap, (struct vm_native *)(void *)body, &carrier->cell);
#else
		body->native_object = object;
		vm_heap_barrier(realm->heap, &body->cell, carrier);
		carrier->internal = vm_value_cell(body);
		vm_heap_barrier(realm->heap, &carrier->cell, body);
#endif
	}

	/* Onto the record's list, once the object holds the body. */
	if (record != NULL)
		gpu_body_link(body, record);

	/* Succeeded: the object and its body. */
	*made = body;
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Gives the body of a value when it is an object of WebGPU of the kind,
 * whether tied to its object or the payload of its listeners; NULL otherwise.
 */
struct gpu_body *
gpu_body_of(
	vm_value value,
	enum gpu_object_kind kind)
{
	struct gpu_body *body;
	struct vm_cell *cell;
#if VM_HEAP_NEW
	struct vm_native *native;
#else
	struct vm_object *object;
	struct vm_cell *internal;
#endif
	int is_object;

	/* Only an object has a body. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;

	/* The body tied to the object. */
	cell = NULL;
#if VM_HEAP_NEW
	native = vm_native_of(value, &gpu_body_class);
	if (native != NULL)
		cell = &native->cell;
	if (cell == NULL)
		cell = bind_event_target_payload(value, &gpu_body_class.cell);
#else
	object = vm_object_of(value);
	if (object->kind == VM_KIND_PLATFORM && vm_value_is_cell(object->internal)) {
		internal = vm_value_as_cell(object->internal);
		if (internal->type == &gpu_body_type)
			cell = internal;
	}
	if (cell == NULL)
		cell = bind_event_target_payload(value, &gpu_body_type);
#endif
	if (cell == NULL)
		return NULL;

	/* Of the kind asked for. */
	body = (struct gpu_body *)(void *)cell;
	if (body->kind != kind)
		return NULL;

	/* Succeeded: the body. */
	return body;
}

/*
 * Gives the device's body of a device or of an object made of it; NULL when
 * the device is a husk.
 */
struct gpu_body *
gpu_device_of(
	const struct gpu_body *body)
{
	struct gpu_body *device;

	/* The device itself, or the one in the slot. */
	device = gpu_body_of(body->device, GPU_OBJECT_DEVICE);
	if (device == NULL)
		return NULL;

	/* A husk has neither a record nor a handle. */
	if (device->record == NULL || device->handle == NULL)
		return NULL;

	/* Succeeded: the live device. */
	return device;
}

/*
 * Gives the body of the device of a token in a record, or NULL when its object
 * went.
 */
struct gpu_body *
gpu_device_find(
	struct gpu_record *record,
	uint64_t token)
{
	struct gpu_body *body;
	const struct gpu_device *own;
	int error;

	/* The record's devices, under the lock. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return NULL;
	for (body = record->bodies; body != NULL; body = body->next) {
		if (body->kind != GPU_OBJECT_DEVICE)
			continue;
		own = body->own;
		if (own != NULL && own->token == token)
			break;
	}
	wb_static_mutex_unlock(&webgpu_lock);

	/* Succeeded: the body, or NULL. */
	return body;
}

/*
 * Makes the object of a new handle of a device, of the device's record and
 * window; a device without a record makes a husk.  The handle is taken, also
 * when this fails.  0, ENOMEM or VM_THROWN.
 */
int
gpu_child_make(
	struct vm_realm *realm,
	vm_value device,
	enum gpu_object_kind kind,
	struct webgpu_object *handle,
	vm_value label,
	struct gpu_body **made,
	vm_value *result)
{
	struct gpu_body *parent;
	struct gpu_body *body;
	struct gpu_record *record;
	struct vm_realm *home;
	vm_value kept;
	vm_value text;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept = device;
	text = label;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_argument(realm->heap, &text);

	/* The device's record and realm; a husk device takes the handle back at once. */
	parent = gpu_body_of(kept, GPU_OBJECT_DEVICE);
	record = NULL;
	home = realm;
	if (parent != NULL) {
		record = parent->record;
		if (parent->window != NULL)
			home = parent->window->realm;
	}
	if (record == NULL && handle != NULL) {
		webgpu_object_release(handle);
		handle = NULL;
	}

	/* The object, which keeps its device and label. */
	status = gpu_body_make(home, kind, record, handle, &body, result);
	if (status != 0) {
		if (handle != NULL)
			webgpu_client_release_object(record->client, handle);
		return vm_pin_return(realm->heap, mark, status);
	}
	vm_write(realm->heap, &body->cell, &body->device, kept);
	vm_write(realm->heap, &body->cell, &body->label, text);
	*made = body;

	/* Succeeded: the child object. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Moves a body to another record, as a request is asked of a new run; the
 * body has no handle yet.
 */
void
gpu_body_move(
	struct gpu_body *body,
	struct gpu_record *record)
{
	int error;

	/* Off the old list and onto the new one. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	gpu_body_unlink(body);
	wb_static_mutex_unlock(&webgpu_lock);
	gpu_body_link(body, record);
}

/*
 * Takes a body off its record's list, leaving its handle on the dead list;
 * the caller holds the lock.
 */
void
gpu_body_unlink(
	struct gpu_body *body)
{
	struct gpu_record *record;
	struct gpu_buffer_values *values;
	struct gpu_buffer *state;

	/* A body of no record is on no list. */
	record = body->record;
	if (record == NULL)
		return;

	/* Off the list. */
	if (body->previous != NULL)
		body->previous->next = body->next;
	else
		record->bodies = body->next;
	if (body->next != NULL)
		body->next->previous = body->previous;
	body->next = NULL;
	body->previous = NULL;
	body->record = NULL;
	record->body_count--;

	/* A buffer's handle goes with what the page's side has of it, which the page's thread releases. */
	if (body->kind == GPU_OBJECT_BUFFER && body->handle != NULL) {
		values = body->own;
		state = values->state;
		values->state = NULL;
		state->body_gone = 1U;
		state->dead_next = record->dead_buffers;
		record->dead_buffers = state;
		body->handle = NULL;
	}

	/* Its handle waits for the page's thread to release it. */
	if (body->handle != NULL) {
		body->handle->orphan_next = record->dead;
		record->dead = body->handle;
		body->handle = NULL;
	}
}

/* Puts a body on a record's list. */
static void
gpu_body_link(
	struct gpu_body *body,
	struct gpu_record *record)
{
	int error;

	/* At the head, under the lock. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	body->record = record;
	body->record_number = record->number;
	body->previous = NULL;
	body->next = record->bodies;
	if (record->bodies != NULL)
		record->bodies->previous = body;
	record->bodies = body;
	record->body_count++;
	wb_static_mutex_unlock(&webgpu_lock);
}

/* Gives the prototype of a kind's interface in a realm's window. */
static int
gpu_prototype_of(
	struct vm_realm *realm,
	enum gpu_object_kind kind,
	vm_value *prototype)
{
	struct bind_window *window;
	struct vm_object *found;
	uint32_t number;
	int error;

	/* The features of the language are made outside the surface table, and the window keeps their prototype. */
	window = bind_window_of(realm);
	if (kind == GPU_OBJECT_LANGUAGE) {
		if (window->webgpu == NULL || window->webgpu->language_prototype == VM_VALUE_UNDEFINED)
			return EINVAL;
		*prototype = window->webgpu->language_prototype;
		return 0;
	}

	/* The surface table's, whatever the page did with the global name. */
	error = bind_surface_number(gpu_kind_names[kind], &number);
	if (error != 0)
		return error;
	found = NULL;
	error = bind_surface_prototype(window, number, &found);
	if (error != 0)
		return error;
	*prototype = vm_value_cell(found);

	/* Succeeded: the prototype. */
	return 0;
}

/* Marks the values a body keeps; a tied body's object is the collector's own to keep. */
static void
gpu_body_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct gpu_body *body;
	size_t index;

	/* The device, the parts and the label. */
	body = (struct gpu_body *)(void *)cell;
#if !VM_HEAP_NEW
	vm_visit_value(visitor, &body->native_object);
#endif
	vm_visit_value(visitor, &body->device);
	for (index = 0; index < GPU_BODY_PARTS; index++)
		vm_visit_value(visitor, &body->parts[index]);
	vm_visit_value(visitor, &body->label);
}

/*
 * Ends a body that is dead: off its record's list, its handle or its buffer on
 * the dead list, and its C values freed.  It allocates nothing in the heap and
 * calls no client.
 */
static void
gpu_body_end(
	struct vm_heap *heap,
	struct gpu_body *body)
{
	const struct gpu_buffer_values *values;
	int error;

	/* A dead buffer's memory is no longer the heap's to count; its ranges may live on. */
	if (body->kind == GPU_OBJECT_BUFFER && body->own != NULL) {
		values = body->own;
		if (values->state != NULL)
			bind_external_tell(heap, &values->state->external, 0U);
	}

	/* Off the list; a husk has neither a record nor a handle. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	if (body->record != NULL)
		gpu_body_unlink(body);
	else
		assert(body->handle == NULL);
	wb_static_mutex_unlock(&webgpu_lock);

	/* The kind's C values. */
	if (body->own != NULL && gpu_kind_ends[body->kind] != NULL)
		gpu_kind_ends[body->kind](body->own);
	body->own = NULL;
}

#if VM_HEAP_NEW
/* The end of a dead native body. */
static void
gpu_body_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	gpu_body_end(heap, (struct gpu_body *)(void *)native);
}
#else
/* The end of a dead body. */
static void
gpu_body_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	gpu_body_end(heap, (struct gpu_body *)(void *)cell);
}
#endif
