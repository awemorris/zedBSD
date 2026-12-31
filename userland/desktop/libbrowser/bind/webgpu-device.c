/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The members of the GPU object (navigator.gpu), of adapters, devices and
 * queues: the request of an adapter and of a device, their features and
 * limits, a device's loss and destroy, the labels, and the features of the
 * WebGPU Shading Language.
 *
 * requestAdapter gives an adapter when the GPU reaches the core of WebGPU, a
 * compatibility request the same one, and null otherwise; a fallback adapter
 * is never given.  Every promise, also of a null, is settled in a task.  The
 * adapter's object is made when the request is, so that it waits with the
 * promise, and it takes the capabilities the answer carries.
 *
 * WGSLLanguageFeatures is a setlike of fixed names; it is made here, outside
 * the surface table, with the shape of the table's interfaces.
 * GPUSupportedFeatures is a setlike of the table's, with the same members.
 *
 * A device and its queue are made when the request is; the answer settles
 * the promise with them, or rejects it.  A device's lost promise is made when
 * the page first reads it, and waits in its window's rows, which keep the
 * device; a device the page let go of without reading lost is freed with its
 * handle.  An adapter makes one device; a device lost before its request was
 * answered does not use the adapter up.
 */

#include "bind/webgpu-internal.h"

#include "bind/surface.h"
#include "js/builtin.h"
#include "webgpu/limits.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The options of a request that decide its answer. */
struct gpu_adapter_options {
	int core_level;		/* "core" or "compatibility" */
	int fallback;		/* forceFallbackAdapter */
};

/* The features of the language the GPU's shaders have, by the bits of a setlike's mask. */
static const struct gpu_name gpu_language_names[] = {
	{ "readonly_and_readwrite_storage_textures", 1U },
	{ "packed_4x8_integer_dot_product", 1U },
	{ "unrestricted_pointer_parameters", 1U },
	{ "pointer_composite_access", 1U },
	{ NULL, 0U }
};

/* The mask that has every name of the language. */
#define GPU_LANGUAGE_MASK	0xfU

/*
 * The names of GPUFeatureName, each with its bit of the device layer, 0 for
 * one the layer never has; a name's place is its bit of a setlike's mask.
 */
static const struct gpu_name gpu_feature_names[] = {
	{ "atomic-vec2u-min-max", 0U },
	{ "bgra8unorm-storage", WEBGPU_FEATURE_BGRA8_STORAGE },
	{ "clip-distances", 0U },
	{ "core-features-and-limits", WEBGPU_FEATURE_CORE },
	{ "depth-clip-control", 0U },
	{ "depth32float-stencil8", WEBGPU_FEATURE_DEPTH32FLOAT_STENCIL8 },
	{ "dual-source-blending", 0U },
	{ "float32-blendable", WEBGPU_FEATURE_FLOAT32_BLENDABLE },
	{ "float32-filterable", WEBGPU_FEATURE_FLOAT32_FILTERABLE },
	{ "indirect-first-instance", 0U },
	{ "primitive-index", 0U },
	{ "rg11b10ufloat-renderable", WEBGPU_FEATURE_RG11B10_RENDERABLE },
	{ "shader-f16", 0U },
	{ "subgroup-size-control", 0U },
	{ "subgroups", 0U },
	{ "texture-component-swizzle", 0U },
	{ "texture-compression-astc", 0U },
	{ "texture-compression-astc-sliced-3d", 0U },
	{ "texture-compression-bc", WEBGPU_FEATURE_COMPRESSION_BC },
	{ "texture-compression-bc-sliced-3d", 0U },
	{ "texture-compression-etc2", 0U },
	{ "texture-compression-unaligned", 0U },
	{ "texture-formats-tier1", 0U },
	{ "texture-formats-tier2", 0U },
	{ "timestamp-query", 0U },
	{ NULL, 0U }
};

/* One limit of requiredLimits as it was read: not given for undefined. */
struct gpu_limit_given {
	uint64_t value;
	uint8_t given;
};

/* The C values of a request of a device. */
struct gpu_device_request {
	struct gpu_object_descriptor object;	/* first, as GPUObjectDescriptorBase */
	struct gpu_object_descriptor queue;	/* defaultQueue */
	struct gpu_sequence features;		/* uint32_t: the bit of each name, 0 for one the layer never has */
	struct gpu_sequence limits;		/* struct gpu_entry of struct gpu_limit_given */
};

static int gpu_limit_read(struct gpu_reading *reading, vm_value value, void *place);

/* The members of GPUObjectDescriptorBase, which every descriptor inherits. */
static const struct gpu_member gpu_object_members[] = {
	{ "label", GPU_MEMBER_TEXT, 0, 0, offsetof(struct gpu_object_descriptor, label), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUObjectDescriptorBase, for the descriptors that inherit it. */
const struct gpu_dictionary gpu_object_dictionary = { "GPUObjectDescriptorBase", gpu_object_members, sizeof(struct gpu_object_descriptor), NULL };

/* The members of a dictionary that has only the inherited ones. */
static const struct gpu_member gpu_no_members[] = {
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUQueueDescriptor. */
static const struct gpu_dictionary gpu_queue_dictionary = { "GPUQueueDescriptor", gpu_no_members, sizeof(struct gpu_object_descriptor), &gpu_object_dictionary };

/* One element of requiredFeatures, a GPUFeatureName. */
static const struct gpu_member gpu_feature_element = { NULL, GPU_MEMBER_ENUM, 0, 0, 0, 0, 0U, gpu_feature_names, NULL, NULL, NULL };

/* The number of a limit, when it is not undefined. */
static const struct gpu_member gpu_limit_number = { "requiredLimits", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_limit_given, value), 0, 0U, NULL, NULL, NULL, NULL };

/* The size of an element of requiredLimits. */
static const struct gpu_dictionary gpu_limit_size = { "GPUSize64", gpu_no_members, sizeof(struct gpu_limit_given), NULL };

/* One value of requiredLimits, (GPUSize64 or undefined). */
static const struct gpu_member gpu_limit_element = { NULL, GPU_MEMBER_CUSTOM, 0, 0, 0, 0, 0U, NULL, &gpu_limit_size, NULL, gpu_limit_read };

/* The members of GPUDeviceDescriptor, in the order they are read. */
static const struct gpu_member gpu_device_members[] = {
	{ "defaultQueue", GPU_MEMBER_DICTIONARY, 0, 0, offsetof(struct gpu_device_request, queue), 0, 0U, NULL, &gpu_queue_dictionary, NULL, NULL },
	{ "requiredFeatures", GPU_MEMBER_SEQUENCE, 0, 0, offsetof(struct gpu_device_request, features), 0, 0U, NULL, NULL, &gpu_feature_element, NULL },
	{ "requiredLimits", GPU_MEMBER_RECORD, 0, 0, offsetof(struct gpu_device_request, limits), 0, 0U, NULL, NULL, &gpu_limit_element, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUDeviceDescriptor. */
static const struct gpu_dictionary gpu_device_dictionary = { "GPUDeviceDescriptor", gpu_device_members, sizeof(struct gpu_device_request), &gpu_object_dictionary };

static int gpu_options_read(struct vm_realm *realm, vm_value value, struct gpu_adapter_options *options);
static int gpu_adapter_request(struct bind_window *window, vm_value *result);
static int gpu_adapter_ask(struct gpu_record *record, uint64_t *number);
static const char *gpu_failure_line(int failure);
static int gpu_adapter_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static int gpu_adapter_none(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static int gpu_device_ask(struct vm_realm *realm, vm_value adapter, const struct gpu_device_request *request, vm_value *result);
static int gpu_device_send(struct vm_realm *realm, vm_value adapter, struct gpu_record *record, uint32_t features, const struct gpu_device_request *request, vm_value *result);
static int gpu_device_put(struct gpu_record *record, struct gpu_body *device, uint32_t features, const struct gpu_device_request *request, uint64_t *number);
static int gpu_device_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static void gpu_device_refuse_consumed(struct gpu_record *record, struct gpu_body *device);
static void gpu_unmapping_abort(void *context, uint64_t promise);
static void gpu_unmapping_detach(void *context, struct webgpu_client_buffer *buffer, uint64_t offset, uint64_t size, void *address);
static void gpu_device_unmap_destroy(struct gpu_record *record, struct gpu_body *device);
static int gpu_lost_make(struct vm_realm *realm, vm_value device, vm_value *result);
static int gpu_lost_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static int gpu_part(struct vm_realm *realm, vm_value owner, struct gpu_body *body, enum gpu_object_kind kind, void *own, vm_value *result);
static int gpu_features_of(struct vm_realm *realm, vm_value this_value, enum gpu_object_kind kind, vm_value *result);
static int gpu_limits_of(struct vm_realm *realm, vm_value this_value, enum gpu_object_kind kind, vm_value *result);
static int gpu_info_of(struct vm_realm *realm, vm_value this_value, enum gpu_object_kind kind, vm_value *result);
static const struct webgpu_capabilities *gpu_capabilities_of(const struct gpu_body *body);
static int gpu_label_of(struct vm_realm *realm, vm_value this_value, enum gpu_object_kind kind, vm_value *result);
static int gpu_label_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, enum gpu_object_kind kind);
static int gpu_setlike_of(vm_value value, const struct gpu_name **names, uint32_t *mask);
static int gpu_setlike_list(struct vm_realm *realm, const struct gpu_name *names, uint32_t mask, int pairs, vm_value *result);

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
	wait->record_number = record->number;
	wait->number = number;
	wait->retried = 1U;

	/* Succeeded: the wait waits for the new run. */
	return 1;
}

/*
 * GPUAdapter.requestDevice(descriptor): a promise of a device.
 */
int
gpu_request_device(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_device_request request;
	struct gpu_reading reading;
	const struct gpu_body *body;
	vm_value asked;
	vm_value self;
	size_t mark;
	int status;

	/* A this that is no adapter rejects. */
	body = gpu_body_of(this_value, GPU_OBJECT_ADAPTER);
	if (body == NULL) {
		status = bind_throw_illegal(realm);
		return gpu_rejected_thrown(realm, status, result);
	}

	/* Keeps the adapter over the descriptor's getters. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	asked = VM_VALUE_UNDEFINED;
	if (count != 0U)
		asked = args[0];

	/* The descriptor, converted before the adapter is looked at. */
	gpu_reading_begin(&reading, realm, "Failed to execute 'requestDevice' on 'GPUAdapter'");
	status = gpu_reading_dictionary(&reading, &gpu_device_dictionary, asked, &request);
	if (status == 0)
		status = gpu_device_ask(realm, self, &request, result);
	gpu_reading_end(&reading);
	if (status != 0)
		status = gpu_rejected_thrown(realm, status, result);

	/* Reports whether the promise waits or was rejected. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Takes the loss of a device, and queues the task of its lost promise when the
 * page read it.  The event's text stays the caller's.
 */
void
gpu_device_lose(
	struct gpu_record *record,
	struct webgpu_event *event)
{
	struct gpu_body *body;
	struct gpu_device *own;
	const char *message;

	/* A device whose object went has nobody to tell. */
	body = gpu_device_find(record, event->token);
	if (body == NULL)
		return;
	own = body->own;
	if (own->lost)
		return;

	/* The reason and the message, which a loss of the client's own has none of. */
	own->lost = 1U;
	own->reason_destroyed = event->state != 0U;
	message = event->text;
	if (message == NULL)
		message = own->reason_destroyed ? "the device was destroyed" : "the GPU was lost";
	snprintf(own->message, sizeof(own->message), "%s", message);

	/* The lost promises the page reads wait in their windows' rows. */
	gpu_wait_row_arrive(record->heap, body->device);
}

/*
 * GPUAdapter.features.
 */
int
gpu_adapter_features(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The set the adapter keeps. */
	status = gpu_features_of(realm, this_value, GPU_OBJECT_ADAPTER, result);
	if (status != 0)
		return status;

	/* Succeeded: the features. */
	return 0;
}

/*
 * GPUAdapter.limits.
 */
int
gpu_adapter_limits(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The object the adapter keeps. */
	status = gpu_limits_of(realm, this_value, GPU_OBJECT_ADAPTER, result);
	if (status != 0)
		return status;

	/* Succeeded: the limits. */
	return 0;
}

/*
 * GPUAdapter.info.
 */
int
gpu_adapter_info(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The object the adapter keeps. */
	status = gpu_info_of(realm, this_value, GPU_OBJECT_ADAPTER, result);
	if (status != 0)
		return status;

	/* Succeeded: the information. */
	return 0;
}

/*
 * GPUDevice.features.
 */
int
gpu_device_features(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The set the device keeps. */
	status = gpu_features_of(realm, this_value, GPU_OBJECT_DEVICE, result);
	if (status != 0)
		return status;

	/* Succeeded: the features. */
	return 0;
}

/*
 * GPUDevice.limits.
 */
int
gpu_device_limits(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The object the device keeps. */
	status = gpu_limits_of(realm, this_value, GPU_OBJECT_DEVICE, result);
	if (status != 0)
		return status;

	/* Succeeded: the limits. */
	return 0;
}

/*
 * GPUDevice.adapterInfo.
 */
int
gpu_device_adapter_info(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The object the device keeps. */
	status = gpu_info_of(realm, this_value, GPU_OBJECT_DEVICE, result);
	if (status != 0)
		return status;

	/* Succeeded: the information. */
	return 0;
}

/*
 * GPUDevice.queue: the queue made with the device.
 */
int
gpu_device_queue(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a device has one. */
	body = gpu_body_of(this_value, GPU_OBJECT_DEVICE);
	if (body == NULL)
		return bind_throw_illegal(realm);
	*result = body->parts[GPU_OBJECT_QUEUE];

	/* Succeeded: the queue. */
	return 0;
}

/*
 * GPUDevice.lost: the same promise each time, which resolves when the device
 * is lost.
 */
int
gpu_device_lost(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;
	struct vm_realm *home;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A promise attribute rejects for a this that is no device. */
	body = gpu_body_of(this_value, GPU_OBJECT_DEVICE);
	if (body == NULL) {
		status = bind_throw_illegal(realm);
		return gpu_rejected_thrown(realm, status, result);
	}

	/* The one made before. */
	if (body->parts[GPU_OBJECT_LOST_INFO] != VM_VALUE_UNDEFINED) {
		*result = body->parts[GPU_OBJECT_LOST_INFO];
		return 0;
	}

	/* A new one, in the device's realm. */
	home = realm;
	if (body->window != NULL)
		home = body->window->realm;
	status = gpu_lost_make(home, this_value, result);
	if (status != 0)
		return status;

	/* Succeeded: the promise. */
	return 0;
}

/*
 * GPUDevice.destroy(): the device is lost as destroyed; a second call does
 * nothing.
 */
int
gpu_device_destroy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_body *body;
	struct gpu_device *own;
	struct gpu_window *held;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a device has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_DEVICE);
	if (body == NULL)
		return bind_throw_illegal(realm);
	*result = VM_VALUE_UNDEFINED;

	/* A husk, or a device destroyed already, has nothing left to do. */
	own = body->own;
	if (body->record == NULL || body->handle == NULL || own->destroyed)
		return 0;
	own->destroyed = 1U;

	/* The buffers first, then the device; its loss comes as a reply. */
	held = NULL;
	if (body->window != NULL)
		held = body->window->webgpu;
	gpu_buffers_part(body->record, own->token);
	gpu_device_unmap_destroy(body->record, body);

	/* The maps that were cancelled are rejected once the client is done with. */
	if (held != NULL) {
		status = gpu_wait_reject_aborted(held);
		if (status != 0)
			return status;
	}

	/* Succeeded: the device is on its way to be lost. */
	return 0;
}

/*
 * GPUDevice.label.
 */
int
gpu_device_label(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The string as the page set it. */
	status = gpu_label_of(realm, this_value, GPU_OBJECT_DEVICE, result);
	if (status != 0)
		return status;

	/* Succeeded: the label. */
	return 0;
}

/*
 * Sets GPUDevice.label, which the layer is told.
 */
int
gpu_device_label_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The new string. */
	status = gpu_label_set(realm, this_value, args, count, GPU_OBJECT_DEVICE);
	if (status != 0)
		return status;
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: the label is set. */
	return 0;
}

/*
 * GPUQueue.label.
 */
int
gpu_queue_label(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The string as the page set it. */
	status = gpu_label_of(realm, this_value, GPU_OBJECT_QUEUE, result);
	if (status != 0)
		return status;

	/* Succeeded: the label. */
	return 0;
}

/*
 * Sets GPUQueue.label.
 */
int
gpu_queue_label_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The new string. */
	status = gpu_label_set(realm, this_value, args, count, GPU_OBJECT_QUEUE);
	if (status != 0)
		return status;
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: the label is set. */
	return 0;
}

/*
 * GPUBuffer.label.
 */
int
gpu_buffer_label(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The string as the page set it. */
	status = gpu_label_of(realm, this_value, GPU_OBJECT_BUFFER, result);
	if (status != 0)
		return status;

	/* Succeeded: the label. */
	return 0;
}

/*
 * Sets GPUBuffer.label, which the layer is told.
 */
int
gpu_buffer_label_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The new string. */
	status = gpu_label_set(realm, this_value, args, count, GPU_OBJECT_BUFFER);
	if (status != 0)
		return status;
	*result = VM_VALUE_UNDEFINED;

	/* Succeeded: the label is set. */
	return 0;
}

/*
 * The attributes of GPUAdapterInfo: the one GPU is not named to the pages.
 */
int
gpu_info_member(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;
	const char *member;
	int differs;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only the information has them. */
	body = gpu_body_of(this_value, GPU_OBJECT_ADAPTER_INFO);
	if (body == NULL)
		return bind_throw_illegal(realm);
	status = gpu_callee_member(realm, &member);
	if (status != 0)
		return status;

	/* The subgroups' range and whether it falls back are fixed. */
	differs = strcmp(member, "subgroupMinSize");
	if (differs == 0) {
		*result = vm_value_int32(4);
		return 0;
	}
	differs = strcmp(member, "subgroupMaxSize");
	if (differs == 0) {
		*result = vm_value_int32(128);
		return 0;
	}
	differs = strcmp(member, "isFallbackAdapter");
	if (differs == 0) {
		*result = VM_VALUE_FALSE;
		return 0;
	}

	/* vendor, architecture, device and description are empty. */
	status = bind_string(realm, "", result);
	if (status != 0)
		return status;

	/* Succeeded: the empty string. */
	return 0;
}

/*
 * The attributes of GPUSupportedLimits, by the layer's names of the limits.
 */
int
gpu_limit_member(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;
	const struct webgpu_limit_info *info;
	const char *member;
	uint64_t value;
	uint32_t index;
	int differs;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only the limits have them. */
	body = gpu_body_of(this_value, GPU_OBJECT_LIMITS);
	if (body == NULL)
		return bind_throw_illegal(realm);
	status = gpu_callee_member(realm, &member);
	if (status != 0)
		return status;

	/* The limit of the name. */
	for (index = 0U; index < WEBGPU_LIMIT_COUNT; index++) {
		info = webgpu_limit_info(index);
		differs = strcmp(info->name, member);
		if (differs != 0)
			continue;
		value = webgpu_limit_get(body->own, index);
		*result = vm_value_number((double)value);
		return 0;
	}

	/* A name of the table is a limit of the layer's. */
	return EINVAL;
}

/*
 * The attributes of GPUDeviceLostInfo.
 */
int
gpu_lost_member(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;
	const struct gpu_lost *lost;
	const char *member;
	int differs;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only the information of a loss has them. */
	body = gpu_body_of(this_value, GPU_OBJECT_LOST_INFO);
	if (body == NULL)
		return bind_throw_illegal(realm);
	status = gpu_callee_member(realm, &member);
	if (status != 0)
		return status;
	lost = body->own;

	/* The reason's name. */
	differs = strcmp(member, "reason");
	if (differs == 0) {
		status = bind_string(realm, lost->destroyed ? "destroyed" : "unknown", result);
		if (status != 0)
			return status;
		return 0;
	}

	/* The layer's message. */
	status = gpu_text_string(realm, lost->message, strlen(lost->message), result);
	if (status != 0)
		return status;

	/* Succeeded: the message. */
	return 0;
}

/*
 * The size of a setlike.
 */
int
gpu_setlike_size(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_name *names;
	uint32_t mask;
	uint32_t index;
	uint32_t size;
	int found;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a set has it. */
	found = gpu_setlike_of(this_value, &names, &mask);
	if (!found)
		return bind_throw_illegal(realm);

	/* The bits of the mask. */
	size = 0U;
	for (index = 0U; names[index].name != NULL; index++) {
		if ((mask & (1U << index)) != 0U)
			size++;
	}
	*result = vm_value_number((double)size);

	/* Succeeded: the size. */
	return 0;
}

/*
 * Tells whether a setlike has a name.
 */
int
gpu_setlike_has(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_name *names;
	struct vm_string *string;
	uint32_t mask;
	uint32_t index;
	int found;
	int equal;
	int status;

	/* Only a set has it, and it asks for a name. */
	found = gpu_setlike_of(this_value, &names, &mask);
	if (!found)
		return bind_throw_illegal(realm);
	if (count == 0U)
		return vm_throw_type_error(realm, "Failed to execute 'has': 1 argument required, but only 0 present.");
	status = bind_to_string(realm, args[0], &string);
	if (status != 0)
		return status;

	/* Among the names the mask has. */
	*result = VM_VALUE_FALSE;
	for (index = 0U; names[index].name != NULL; index++) {
		if ((mask & (1U << index)) == 0U)
			continue;
		equal = vm_string_equal_ascii(string, names[index].name);
		if (equal)
			*result = VM_VALUE_TRUE;
	}

	/* Succeeded: whether it has it. */
	return 0;
}

/*
 * Calls a function with each name of a setlike, as the name and its key, and
 * the set.
 */
int
gpu_setlike_for_each(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_name *names;
	vm_value arguments[3];
	vm_value callback;
	vm_value receiver;
	vm_value ignored;
	uint32_t mask;
	uint32_t index;
	size_t mark;
	int callable;
	int found;
	int status;

	/* Only a set has it, and it takes a function. */
	found = gpu_setlike_of(this_value, &names, &mask);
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
	for (index = 0U; names[index].name != NULL; index++) {
		if ((mask & (1U << index)) == 0U)
			continue;
		status = bind_string(realm, names[index].name, &arguments[0]);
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

/*
 * An iterator of the names of a setlike (values, keys and the iteration).
 */
int
gpu_setlike_values(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_name *names;
	uint32_t mask;
	int found;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a set has it. */
	found = gpu_setlike_of(this_value, &names, &mask);
	if (!found)
		return bind_throw_illegal(realm);
	status = gpu_setlike_list(realm, names, mask, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the iterator. */
	return 0;
}

/*
 * An iterator of the pairs of a setlike.
 */
int
gpu_setlike_entries(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_name *names;
	uint32_t mask;
	int found;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a set has it. */
	found = gpu_setlike_of(this_value, &names, &mask);
	if (!found)
		return bind_throw_illegal(realm);
	status = gpu_setlike_list(realm, names, mask, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the iterator. */
	return 0;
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
	struct gpu_adapter *own;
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
	own = calloc(1U, sizeof(*own));
	if (own == NULL)
		return ENOMEM;
	own->capabilities = *capabilities;
	body->own = own;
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

/* Queues the request of a device for an adapter's body, or throws why there is none. */
static int
gpu_device_ask(
	struct vm_realm *realm,
	vm_value adapter,
	const struct gpu_device_request *request,
	vm_value *result)
{
	const struct gpu_body *body;
	const struct gpu_adapter *own;
	const uint32_t *asked;
	uint32_t features;
	uint32_t index;
	int status;

	/* A husk gives no device. */
	body = gpu_body_of(adapter, GPU_OBJECT_ADAPTER);
	if (body->record == NULL || body->record->run == NULL || body->window == NULL || body->window->detached || body->own == NULL) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'requestDevice' on 'GPUAdapter': The adapter's page went away.");
		return status;
	}
	own = body->own;

	/* Every feature asked for must be the adapter's. */
	features = 0U;
	asked = request->features.items;
	for (index = 0U; index < request->features.count; index++) {
		if (asked[index] == 0U || (own->capabilities.features & asked[index]) == 0U) {
			status = vm_throw_type_error(realm, "Failed to execute 'requestDevice' on 'GPUAdapter': A required feature is not supported by the adapter.");
			return status;
		}
		features |= asked[index];
	}

	/* An adapter makes one device. */
	if (own->consumed) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'requestDevice' on 'GPUAdapter': The adapter was used for a device already.");
		return status;
	}

	/* The device, in the adapter's realm. */
	status = gpu_device_send(body->window->realm, adapter, body->record, features, request, result);
	if (status != 0)
		return status;

	/* Succeeded: the promise waits. */
	return 0;
}

/* Makes the objects of a device and its queue, sends the request and waits for the answer. */
static int
gpu_device_send(
	struct vm_realm *realm,
	vm_value adapter,
	struct gpu_record *record,
	uint32_t features,
	const struct gpu_device_request *request,
	vm_value *result)
{
	struct gpu_device *own;
	struct gpu_body *device;
	struct gpu_body *queue;
	vm_value device_object;
	vm_value queue_object;
	vm_value label;
	uint64_t number;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &adapter);
	vm_pin_local(realm->heap, &device_object);
	vm_pin_local(realm->heap, &queue_object);
	vm_pin_local(realm->heap, &label);

	/* What the device can do until the answer says it: what was asked, at the default limits. */
	own = calloc(1U, sizeof(*own));
	if (own == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	own->token = ++record->tokens;
	own->capabilities.features = features | WEBGPU_FEATURE_CORE;
	webgpu_limits_default(0, &own->capabilities.limits);

	/* The device's object, which takes the values. */
	status = gpu_body_make(realm, GPU_OBJECT_DEVICE, record, NULL, &device, &device_object);
	if (status != 0) {
		free(own);
		return vm_pin_return(realm->heap, mark, status);
	}
	device->own = own;
	status = gpu_text_string(realm, request->object.label.bytes, request->object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_write(realm->heap, &device->cell, &device->label, label);

	/* Its queue, and the adapter until the answer. */
	status = gpu_text_string(realm, request->queue.label.bytes, request->queue.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = gpu_child_make(realm, device_object, GPU_OBJECT_QUEUE, NULL, label, &queue, &queue_object);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_write(realm->heap, &device->cell, &device->parts[GPU_OBJECT_QUEUE], queue_object);
	vm_write(realm->heap, &device->cell, &device->parts[GPU_OBJECT_ADAPTER], adapter);

	/* The command and the wait. */
	status = gpu_device_put(record, device, features, request, &number);
	if (status == EINVAL) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'requestDevice' on 'GPUAdapter': The required limits are too long.");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = gpu_wait_add(realm, record, number, device_object, gpu_device_settle, result);

	/* Reports whether the promise waits. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Queues requestDevice with the limits' names and values, giving the device's body its handle.  0, EINVAL or ENOMEM. */
static int
gpu_device_put(
	struct gpu_record *record,
	struct gpu_body *device,
	uint32_t features,
	const struct gpu_device_request *request,
	uint64_t *number)
{
	struct webgpu_device_descriptor descriptor;
	struct webgpu_limit_request *limits;
	struct webgpu_object *handle;
	const struct gpu_entry *entries;
	const struct gpu_limit_given *given;
	const struct gpu_device *own;
	char *names;
	size_t length;
	uint32_t index;
	uint32_t count;
	int error;

	/* The names the limits given point into, one after the other. */
	entries = request->limits.items;
	length = 0U;
	for (index = 0U; index < request->limits.count; index++)
		length += entries[index].key.length;
	if (length > UINT32_MAX / 2U)
		return EINVAL;
	limits = calloc(request->limits.count + 1U, sizeof(*limits));
	names = malloc(length + 1U);
	if (limits == NULL || names == NULL) {
		free(limits);
		free(names);
		return ENOMEM;
	}

	/* Each limit given, with its name. */
	length = 0U;
	count = 0U;
	for (index = 0U; index < request->limits.count; index++) {
		given = entries[index].value;
		if (!given->given)
			continue;
		limits[count].name = (uint32_t)length;
		limits[count].length = (uint32_t)entries[index].key.length;
		limits[count].value = given->value;
		memcpy(names + length, entries[index].key.bytes, entries[index].key.length);
		length += entries[index].key.length;
		count++;
	}

	/* The descriptor, which the command copies. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.features = features;
	descriptor.limits = limits;
	descriptor.limit_count = count;
	descriptor.text = names;
	descriptor.label = request->object.label.bytes;

	/* The dead handles go first, so the session's count of devices does not hold them. */
	gpu_record_release_dead(record);

	/* The handle, the layer's once the command is queued. */
	handle = webgpu_object_make(WEBGPU_KIND_DEVICE);
	if (handle == NULL) {
		free(limits);
		free(names);
		return ENOMEM;
	}
	own = device->own;
	error = webgpu_client_request_device(record->client, (struct webgpu_device *)(void *)handle, own->token, &descriptor, number);
	free(limits);
	free(names);
	if (error != 0) {
		webgpu_object_release(handle);
		return error;
	}
	device->handle = handle;

	/* Succeeded: the command is queued. */
	return 0;
}

/* Reads one value of requiredLimits; undefined asks for nothing. */
static int
gpu_limit_read(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct gpu_limit_given *given;
	int status;

	/* The place is zeroed: not given. */
	given = place;
	if (value == VM_VALUE_UNDEFINED)
		return 0;

	/* Any other value is a GPUSize64, null being 0. */
	status = gpu_reading_value(reading, &gpu_limit_number, value, given);
	if (status != 0)
		return status;
	given->given = 1U;

	/* Succeeded: the limit is asked for. */
	return 0;
}

/* Settles a request of a device by its answer. */
static int
gpu_device_settle(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	const struct gpu_body *adapter;
	struct gpu_adapter *adapted;
	struct gpu_body *device;
	struct gpu_device *own;
	const char *message;
	vm_value lost;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &subject);
	vm_pin_argument(realm->heap, &promise);

	/* The device and its adapter, whose slot is free again. */
	device = gpu_body_of(subject, GPU_OBJECT_DEVICE);
	adapter = gpu_body_of(device->parts[GPU_OBJECT_ADAPTER], GPU_OBJECT_ADAPTER);
	if (adapter == NULL || adapter->own == NULL || device->record == NULL || event == NULL) {
		status = gpu_reject_dom(realm, promise, "OperationError", "Failed to execute 'requestDevice' on 'GPUAdapter': The device could not be made.");
		return vm_pin_return(realm->heap, mark, status);
	}
	adapted = adapter->own;
	own = device->own;
	vm_write(realm->heap, &device->cell, &device->parts[GPU_OBJECT_ADAPTER], VM_VALUE_UNDEFINED);

	/* A refusal rejects; a client that broke gives a device lost already. */
	if (event->error != WEBGPU_ERROR_NONE && device->record->client->broken == 0U) {
		message = event->text;
		if (message == NULL)
			message = "Failed to execute 'requestDevice' on 'GPUAdapter': The device could not be made.";
		status = gpu_reject_dom(realm, promise, "OperationError", message);
		return vm_pin_return(realm->heap, mark, status);
	}
	if (event->error != WEBGPU_ERROR_NONE || event->data == NULL) {
		own->lost = 1U;
		snprintf(own->message, sizeof(own->message), "%s", "the GPU was lost");
	} else if (adapted->consumed) {
		gpu_device_refuse_consumed(device->record, device);
		status = gpu_reject_dom(realm, promise, "OperationError", "Failed to execute 'requestDevice' on 'GPUAdapter': The adapter was used for a device already.");
		return vm_pin_return(realm->heap, mark, status);
	} else {
		own->capabilities = *(const struct webgpu_capabilities *)event->data;
		if (!own->lost)
			adapted->consumed = 1U;
	}

	/* A device lost before its answer has its lost resolved first. */
	if (own->lost && device->parts[GPU_OBJECT_LOST_INFO] == VM_VALUE_UNDEFINED) {
		status = gpu_lost_make(realm, subject, &lost);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	status = vm_promise_resolve(realm, promise, subject);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the request has its device. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Destroys and lets go of a device whose adapter was used while it was asked for. */
static void
gpu_device_refuse_consumed(
	struct gpu_record *record,
	struct gpu_body *device)
{
	struct webgpu_object *handle;

	/* The layer destroys it and then releases it. */
	gpu_device_unmap_destroy(record, device);
	handle = device->handle;
	device->handle = NULL;
	webgpu_client_release_object(record->client, handle);
}

/* Tells an unmap of a destroyed device that a map's promise is cancelled; no map is made yet. */
static void
gpu_unmapping_abort(
	void *context,
	uint64_t promise)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(promise);
}

/* Tells an unmap of a destroyed device to detach a range; no range is given out yet. */
static void
gpu_unmapping_detach(
	void *context,
	struct webgpu_client_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	void *address)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(offset);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(address);
}

/* Queues the destroy of a device and has it sent. */
static void
gpu_device_unmap_destroy(
	struct gpu_record *record,
	struct gpu_body *device)
{
	struct webgpu_client_unmapping unmapping;
	const struct gpu_device *own;

	/* The client unmaps the device's buffers through these. */
	unmapping.abort = gpu_unmapping_abort;
	unmapping.detach = gpu_unmapping_detach;
	unmapping.context = NULL;
	own = device->own;
	webgpu_client_device_destroy(record->client, (struct webgpu_device *)(void *)device->handle, own->token, &unmapping);
	gpu_queued(record);
}

/* Makes the lost promise of a device and keeps it: resolved at once when the loss is known, else in a row of the window. */
static int
gpu_lost_make(
	struct vm_realm *realm,
	vm_value device,
	vm_value *result)
{
	struct gpu_body *body;
	const struct gpu_device *own;
	vm_value kept;
	vm_value promise;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept = device;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_local(realm->heap, &promise);
	status = vm_promise_create(realm, NULL, &promise);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	body = gpu_body_of(kept, GPU_OBJECT_DEVICE);
	vm_write(realm->heap, &body->cell, &body->parts[GPU_OBJECT_LOST_INFO], promise);

	/* A loss that came already, or the row that waits for it; a husk's promise waits for ever. */
	own = body->own;
	if (own->lost)
		status = gpu_lost_settle(realm, NULL, kept, promise);
	else if (body->window != NULL)
		status = gpu_wait_row_add(body->window->realm, kept, gpu_lost_settle, promise);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*result = promise;

	/* Succeeded: the device keeps its lost promise. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Resolves a lost promise with the information of the device's loss. */
static int
gpu_lost_settle(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	const struct gpu_body *device;
	const struct gpu_device *own;
	struct gpu_body *info;
	struct gpu_lost *lost;
	vm_value object;
	vm_value kept;
	size_t mark;
	int status;

	UNUSED_PARAMETER(event);

	/* What the loss was. */
	device = gpu_body_of(subject, GPU_OBJECT_DEVICE);
	own = device->own;
	lost = calloc(1U, sizeof(*lost));
	if (lost == NULL)
		return ENOMEM;
	lost->destroyed = own->reason_destroyed;
	memcpy(lost->message, own->message, sizeof(lost->message));

	/* The information's object, which takes the values. */
	mark = vm_pin_enter(realm->heap);
	kept = promise;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_local(realm->heap, &object);
	status = gpu_body_make(realm, GPU_OBJECT_LOST_INFO, NULL, NULL, &info, &object);
	if (status != 0) {
		free(lost);
		return vm_pin_return(realm->heap, mark, status);
	}
	info->own = lost;
	status = vm_promise_resolve(realm, kept, object);

	/* Reports the resolving. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes an object of a kind that its owner keeps, of C values from malloc (or NULL), which it takes. */
static int
gpu_part(
	struct vm_realm *realm,
	vm_value owner,
	struct gpu_body *body,
	enum gpu_object_kind kind,
	void *own,
	vm_value *result)
{
	struct gpu_body *made;
	struct vm_realm *home;
	vm_value kept;
	vm_value object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept = owner;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_local(realm->heap, &object);

	/* In the owner's realm. */
	home = realm;
	if (body->window != NULL)
		home = body->window->realm;
	status = gpu_body_make(home, kind, NULL, NULL, &made, &object);
	if (status != 0) {
		free(own);
		return vm_pin_return(realm->heap, mark, status);
	}
	made->own = own;
	vm_write(realm->heap, &body->cell, &body->parts[kind], object);
	*result = object;

	/* Succeeded: the owner keeps it. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* The GPUSupportedFeatures of an adapter or a device, the same each time. */
static int
gpu_features_of(
	struct vm_realm *realm,
	vm_value this_value,
	enum gpu_object_kind kind,
	vm_value *result)
{
	const struct webgpu_capabilities *capabilities;
	struct gpu_body *body;
	uint32_t *mask;
	uint32_t index;
	int status;

	/* Only an object of the kind has it. */
	body = gpu_body_of(this_value, kind);
	if (body == NULL || body->own == NULL)
		return bind_throw_illegal(realm);
	if (body->parts[GPU_OBJECT_FEATURES] != VM_VALUE_UNDEFINED) {
		*result = body->parts[GPU_OBJECT_FEATURES];
		return 0;
	}

	/* A bit of the mask for each name whose feature it has. */
	capabilities = gpu_capabilities_of(body);
	mask = calloc(1U, sizeof(*mask));
	if (mask == NULL)
		return ENOMEM;
	for (index = 0U; gpu_feature_names[index].name != NULL; index++) {
		if ((capabilities->features & gpu_feature_names[index].value) != 0U)
			*mask |= 1U << index;
	}
	status = gpu_part(realm, this_value, body, GPU_OBJECT_FEATURES, mask, result);
	if (status != 0)
		return status;

	/* Succeeded: the set. */
	return 0;
}

/* The GPUSupportedLimits of an adapter or a device, the same each time. */
static int
gpu_limits_of(
	struct vm_realm *realm,
	vm_value this_value,
	enum gpu_object_kind kind,
	vm_value *result)
{
	const struct webgpu_capabilities *capabilities;
	struct gpu_body *body;
	struct webgpu_limits *limits;
	int status;

	/* Only an object of the kind has it. */
	body = gpu_body_of(this_value, kind);
	if (body == NULL || body->own == NULL)
		return bind_throw_illegal(realm);
	if (body->parts[GPU_OBJECT_LIMITS] != VM_VALUE_UNDEFINED) {
		*result = body->parts[GPU_OBJECT_LIMITS];
		return 0;
	}

	/* A copy of the values. */
	capabilities = gpu_capabilities_of(body);
	limits = malloc(sizeof(*limits));
	if (limits == NULL)
		return ENOMEM;
	*limits = capabilities->limits;
	status = gpu_part(realm, this_value, body, GPU_OBJECT_LIMITS, limits, result);
	if (status != 0)
		return status;

	/* Succeeded: the limits. */
	return 0;
}

/* The GPUAdapterInfo of an adapter or a device, the same each time. */
static int
gpu_info_of(
	struct vm_realm *realm,
	vm_value this_value,
	enum gpu_object_kind kind,
	vm_value *result)
{
	struct gpu_body *body;
	int status;

	/* Only an object of the kind has it. */
	body = gpu_body_of(this_value, kind);
	if (body == NULL)
		return bind_throw_illegal(realm);
	if (body->parts[GPU_OBJECT_ADAPTER_INFO] != VM_VALUE_UNDEFINED) {
		*result = body->parts[GPU_OBJECT_ADAPTER_INFO];
		return 0;
	}

	/* A new one, which the object keeps. */
	status = gpu_part(realm, this_value, body, GPU_OBJECT_ADAPTER_INFO, NULL, result);
	if (status != 0)
		return status;

	/* Succeeded: the information. */
	return 0;
}

/* What an adapter's or a device's body can do. */
static const struct webgpu_capabilities *
gpu_capabilities_of(
	const struct gpu_body *body)
{
	const struct gpu_adapter *adapter;
	const struct gpu_device *device;

	/* The adapter's values, or the device's. */
	if (body->kind == GPU_OBJECT_ADAPTER) {
		adapter = body->own;
		return &adapter->capabilities;
	}
	device = body->own;

	/* Succeeded: the device's. */
	return &device->capabilities;
}

/* The label of a device, a queue or a buffer, empty until one is set. */
static int
gpu_label_of(
	struct vm_realm *realm,
	vm_value this_value,
	enum gpu_object_kind kind,
	vm_value *result)
{
	const struct gpu_body *body;
	int status;

	/* Only an object of the kind has it. */
	body = gpu_body_of(this_value, kind);
	if (body == NULL)
		return bind_throw_illegal(realm);
	if (body->label != VM_VALUE_UNDEFINED) {
		*result = body->label;
		return 0;
	}
	status = bind_string(realm, "", result);
	if (status != 0)
		return status;

	/* Succeeded: the empty label. */
	return 0;
}

/* Sets the label of a device, a queue or a buffer to the USVString of a value; the layer is told of the first and last. */
static int
gpu_label_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	enum gpu_object_kind kind)
{
	struct gpu_body *body;
	struct vm_string *string;
	struct wb_buffer bytes;
	vm_value value;
	vm_value self;
	vm_value label;
	size_t mark;
	int status;

	/* Only an object of the kind has it. */
	body = gpu_body_of(this_value, kind);
	if (body == NULL)
		return bind_throw_illegal(realm);
	value = VM_VALUE_UNDEFINED;
	if (count != 0U)
		value = args[0];

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	vm_pin_local(realm->heap, &label);

	/* The string, whose lone surrogates become U+FFFD through UTF-8. */
	status = bind_to_string(realm, value, &string);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	wb_buffer_init(&bytes);
	status = vm_string_to_utf8(string, &bytes);
	if (status == 0)
		status = gpu_text_string(realm, (const char *)bytes.data, bytes.length, &label);
	if (status == 0)
		status = wb_buffer_append_byte(&bytes, 0U);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return vm_pin_return(realm->heap, mark, status);
	}
	vm_write(realm->heap, &body->cell, &body->label, label);

	/* A live device's or buffer's label goes to the layer; a queue has no object of its own there. */
	if (kind != GPU_OBJECT_QUEUE && body->record != NULL && body->handle != NULL) {
		webgpu_client_label(body->record->client, body->handle, (const char *)bytes.data);
		gpu_queued(body->record);
	}
	wb_buffer_release(&bytes);

	/* Succeeded: the label is set. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * The name of the surface member whose native runs.  0 or EINVAL.
 */
int
gpu_callee_member(
	struct vm_realm *realm,
	const char **name)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	uint32_t number;
	uint32_t index;
	int error;

	/* The interface and member the function was made for. */
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;
	member = bind_surface_entry_member(entry, index);
	if (member == NULL)
		return EINVAL;
	*name = member->name;

	/* Succeeded: the name. */
	return 0;
}

/*
 * Makes a string value of UTF-8 bytes (NULL of none for the empty one).  0 or
 * ENOMEM.
 */
int
gpu_text_string(
	struct vm_realm *realm,
	const char *bytes,
	size_t length,
	vm_value *result)
{
	struct vm_string *string;

	/* The string's cell. */
	string = vm_string_from_utf8(realm->heap, bytes == NULL ? "" : bytes, length);
	if (string == NULL)
		return ENOMEM;
	*result = vm_value_cell(string);

	/* Succeeded: the string. */
	return 0;
}

/* Gives the names of a setlike object of WebGPU; 0 when the value is none. */
static int
gpu_setlike_of(
	vm_value value,
	const struct gpu_name **names,
	uint32_t *mask)
{
	const struct gpu_body *body;

	/* The features of the language. */
	body = gpu_body_of(value, GPU_OBJECT_LANGUAGE);
	if (body != NULL) {
		*names = gpu_language_names;
		*mask = GPU_LANGUAGE_MASK;
		return 1;
	}

	/* The features of an adapter or a device. */
	body = gpu_body_of(value, GPU_OBJECT_FEATURES);
	if (body == NULL || body->own == NULL)
		return 0;
	*names = gpu_feature_names;
	*mask = *(const uint32_t *)body->own;

	/* Succeeded: a setlike. */
	return 1;
}

/* Makes an array of a setlike's names, or of pairs of each with itself, and gives its iterator. */
static int
gpu_setlike_list(
	struct vm_realm *realm,
	const struct gpu_name *names,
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
	for (index = 0U; names[index].name != NULL; index++) {
		if ((mask & (1U << index)) == 0U)
			continue;
		error = bind_string(realm, names[index].name, &string);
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
