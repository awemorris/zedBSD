/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The buffers of WebGPU as a page sees them: createBuffer, mapAsync,
 * getMappedRange, unmap and destroy, and the queue's writeBuffer and
 * onSubmittedWorkDone.
 *
 * The memory of a mapping is the client's, and an ArrayBuffer of
 * getMappedRange is over a part of it.  The memory must never be freed, or
 * handed to the device's thread, while the page or a native function may
 * still write it:
 *
 *  - before unmap, destroy, the device's destroy, or the window's end, every
 *    range given is detached, a mapping for writing is copied into new memory
 *    for the client to give the device, and the old memory waits for the end
 *    of the round (or, past the heap's bound, on the buffer's own list until
 *    no ArrayBuffer of it is left);
 *  - a buffer whose object died keeps its mapping while an ArrayBuffer of it
 *    lives;
 *  - the struct of a buffer is freed when it is released and no ArrayBuffer
 *    of it lives.
 *
 * The body keeps the ArrayBuffers of the present mapping, so they live as long
 * as the buffer is mapped.  Everything here runs on the page's thread, and the
 * end of an ArrayBuffer (a finalizer of the same heap) too; the count of them
 * and the list of memory that waits are under the lock the finalizers take.
 */

#include "bind/webgpu-internal.h"

#include "js/builtin.h"
#include "webgpu/buffer.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The longest ArrayBuffer that can be lent. */
#define GPU_RANGE_LENGTH_MOST	((uint64_t)1U << 31)

/* GPUBufferDescriptor. */
struct gpu_buffer_request {
	struct gpu_object_descriptor object;	/* first, as GPUObjectDescriptorBase */
	uint64_t size;
	uint32_t usage;
	uint8_t mapped;				/* mappedAtCreation */
};

/* The arguments of mapAsync and of getMappedRange, which has no mode. */
struct gpu_map_request {
	uint32_t mode;
	uint8_t sized;				/* size was given */
	uint64_t offset;
	uint64_t size;
};

/* The numbers of writeBuffer. */
struct gpu_write_request {
	uint64_t offset;			/* in the GPUBuffer, in bytes */
	uint64_t data_offset;			/* in the data, in its elements */
	uint64_t size;				/* in the data's elements */
	uint8_t sized;				/* size was given */
};

/* The members of GPUBufferDescriptor, in the order they are read. */
static const struct gpu_member gpu_buffer_members[] = {
	{ "mappedAtCreation", GPU_MEMBER_BOOLEAN, 0, 0, offsetof(struct gpu_buffer_request, mapped), 0, 0U, NULL, NULL, NULL, NULL },
	{ "size", GPU_MEMBER_U64, 1, 0, offsetof(struct gpu_buffer_request, size), 0, 0U, NULL, NULL, NULL, NULL },
	{ "usage", GPU_MEMBER_U32, 1, 0, offsetof(struct gpu_buffer_request, usage), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUBufferDescriptor, which inherits the label. */
static const struct gpu_dictionary gpu_buffer_dictionary = { "GPUBufferDescriptor", gpu_buffer_members, sizeof(struct gpu_buffer_request), &gpu_object_dictionary };

/* The arguments of mapAsync. */
static const struct gpu_member gpu_map_mode = { "mode", GPU_MEMBER_U32, 1, 0, offsetof(struct gpu_map_request, mode), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_map_offset = { "offset", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_map_request, offset), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_map_size = { "size", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_map_request, size), offsetof(struct gpu_map_request, sized), 0U, NULL, NULL, NULL, NULL };

/* The numbers of writeBuffer. */
static const struct gpu_member gpu_write_offset = { "bufferOffset", GPU_MEMBER_U64, 1, 0, offsetof(struct gpu_write_request, offset), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_write_data_offset = { "dataOffset", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_write_request, data_offset), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_write_size = { "size", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_write_request, size), offsetof(struct gpu_write_request, sized), 0U, NULL, NULL, NULL, NULL };

static int gpu_buffer_make(struct vm_realm *realm, vm_value self, const struct gpu_buffer_request *request, vm_value *result);
static int gpu_buffer_start(struct gpu_record *record, struct gpu_body *device, struct gpu_body *body, const struct gpu_buffer_request *request, int *refused);
static int gpu_map_ask(struct vm_realm *realm, vm_value self, const struct gpu_map_request *request, vm_value *result);
static int gpu_map_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static int gpu_range_give(struct vm_realm *realm, struct gpu_body *body, const struct gpu_map_request *request, vm_value *result);
static int gpu_range_keep(struct vm_realm *realm, struct gpu_body *body, unsigned char *address, size_t length, vm_value *result);
static void gpu_range_done(void *context);
static int gpu_buffer_end(struct vm_realm *realm, vm_value this_value, int destroy, vm_value *result);
static void gpu_buffer_part(struct gpu_record *record, struct gpu_body *body, struct gpu_window *held);
static void gpu_buffer_detach(struct gpu_record *record, struct gpu_body *body, struct gpu_buffer *state);
static void gpu_buffer_retire(struct gpu_buffer *state, void *memory, size_t bytes);
static void gpu_buffer_keep(struct gpu_buffer *state, void *memory, size_t bytes);
static size_t gpu_kept_free(struct gpu_kept *kept);
static void gpu_buffer_account(struct gpu_buffer *state);
static void gpu_buffer_release(struct gpu_record *record, struct gpu_buffer *state);
static void gpu_unmapping_nothing_abort(void *context, uint64_t promise);
static void gpu_unmapping_nothing_detach(void *context, struct webgpu_client_buffer *buffer, uint64_t offset, uint64_t size, void *address);
static int gpu_husk_rejected(struct vm_realm *realm, const char *name, const char *message, vm_value *result);
static int gpu_write_copy(struct vm_realm *realm, struct gpu_body *queue, struct gpu_body *buffer, const struct gpu_write_request *request, vm_value data);
static int gpu_done_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);

/*
 * Takes away the memory of every buffer of a device before the client unmaps
 * them for the device's destroy, and releases the buffers whose objects died.
 * The caller allocates nothing in the heap between this and the client's
 * destroy, so no body dies in between.
 */
void
gpu_buffers_part(
	struct gpu_record *record,
	uint64_t token)
{
	struct gpu_body *body;
	struct gpu_window *held;
	const struct gpu_buffer_values *values;

	/* Nothing here allocates in the heap, so the list does not change under the walk. */
	for (body = record->bodies; body != NULL; body = body->next) {
		if (body->kind != GPU_OBJECT_BUFFER || body->handle == NULL)
			continue;
		values = body->own;
		if (values->state->client.token != token)
			continue;
		held = NULL;
		if (body->window != NULL)
			held = body->window->webgpu;
		gpu_buffer_part(record, body, held);
	}

	/* The dead ones of the record are out of the client before it unmaps its buffers. */
	gpu_record_release_dead(record);
}

/*
 * Releases every buffer of a record that a window made (NULL: any) before the
 * window or the record goes; their objects become husks.
 */
void
gpu_buffers_end(
	struct gpu_record *record,
	const struct bind_window *window)
{
	struct webgpu_client_unmapping unmapping;
	struct gpu_body *body;
	struct gpu_body *next;
	struct gpu_buffer_values *values;
	struct gpu_buffer *state;

	/* The ranges are detached here, so the client's callbacks have nothing to do. */
	unmapping.abort = gpu_unmapping_nothing_abort;
	unmapping.detach = gpu_unmapping_nothing_detach;
	unmapping.context = NULL;

	/* Each live buffer of the window. */
	for (body = record->bodies; body != NULL; body = next) {
		next = body->next;
		if (body->kind != GPU_OBJECT_BUFFER || body->handle == NULL)
			continue;
		if (window != NULL && body->window != window)
			continue;
		values = body->own;
		state = values->state;
		gpu_buffer_part(record, body, NULL);
		webgpu_client_buffer_unmap(record->client, &state->client, &unmapping);
		values->state = NULL;
		body->handle = NULL;
		gpu_buffer_release(record, state);
	}
}

/*
 * Releases the buffers whose objects died.
 */
void
gpu_buffers_release_dead(
	struct gpu_record *record)
{
	struct gpu_buffer *state;
	struct gpu_buffer *next;
	int error;

	/* Taken off under the lock, as finalizers add to them. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	state = record->dead_buffers;
	record->dead_buffers = NULL;
	wb_static_mutex_unlock(&webgpu_lock);

	/* Each released, and freed once no ArrayBuffer of it lives. */
	while (state != NULL) {
		next = state->dead_next;
		state->dead_next = NULL;
		gpu_buffer_release(record, state);
		state = next;
	}
}

/*
 * GPUDevice.createBuffer().  A buffer the layer refuses is still an object,
 * whose mapping of mappedAtCreation can be used.
 */
int
gpu_create_buffer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_buffer_request request;
	struct gpu_reading reading;
	const struct gpu_body *body;
	vm_value asked;
	vm_value self;
	size_t mark;
	int status;

	/* Only a device has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_DEVICE);
	if (body == NULL)
		return bind_throw_illegal(realm);

	/* Keeps the device over the descriptor's getters. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	asked = VM_VALUE_UNDEFINED;
	if (count != 0U)
		asked = args[0];

	/* The descriptor, converted before the device is looked at. */
	gpu_reading_begin(&reading, realm, "Failed to execute 'createBuffer' on 'GPUDevice'");
	status = gpu_reading_dictionary(&reading, &gpu_buffer_dictionary, asked, &request);
	if (status == 0)
		status = gpu_buffer_make(realm, self, &request, result);
	gpu_reading_end(&reading);

	/* Reports the buffer or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * The attributes size, usage and mapState of a GPUBuffer.
 */
int
gpu_buffer_member(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;
	const struct gpu_buffer_values *values;
	const struct gpu_buffer *state;
	enum webgpu_client_state mapping;
	const char *name;
	const char *text;
	size_t length;
	int differs;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a buffer has them. */
	body = gpu_body_of(this_value, GPU_OBJECT_BUFFER);
	if (body == NULL)
		return bind_throw_illegal(realm);
	values = body->own;
	status = gpu_callee_member(realm, &name);
	if (status != 0)
		return status;

	/* The size the page asked for. */
	differs = strcmp(name, "size");
	if (differs == 0) {
		*result = vm_value_number((double)values->size);
		return 0;
	}

	/* The uses it asked for. */
	differs = strcmp(name, "usage");
	if (differs == 0) {
		*result = vm_value_number((double)values->usage);
		return 0;
	}

	/* mapState: a map asked is pending until its task, and a husk is unmapped. */
	state = values->state;
	text = "unmapped";
	if (state != NULL && state->map != 0U) {
		text = "pending";
	} else if (state != NULL && state->told) {
		mapping = webgpu_client_buffer_state(&state->client);
		if (mapping == WEBGPU_CLIENT_MAPPED)
			text = "mapped";
	}
	length = strlen(text);
	status = gpu_text_string(realm, text, length, result);
	if (status != 0)
		return status;

	/* Succeeded: the state's name. */
	return 0;
}

/*
 * GPUBuffer.mapAsync().
 */
int
gpu_buffer_map_async(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_map_request request;
	struct gpu_reading reading;
	const struct gpu_body *body;
	vm_value values[3];
	vm_value self;
	size_t mark;
	unsigned index;
	int status;

	/* A this that is no buffer rejects. */
	body = gpu_body_of(this_value, GPU_OBJECT_BUFFER);
	if (body == NULL) {
		status = bind_throw_illegal(realm);
		return gpu_rejected_thrown(realm, status, result);
	}

	/* Keeps the buffer and the arguments over their conversions. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	for (index = 0; index < 3U; index++) {
		values[index] = VM_VALUE_UNDEFINED;
		if (index < count)
			values[index] = args[index];
		vm_pin_argument(realm->heap, &values[index]);
	}

	/* The arguments, converted before the buffer is looked at. */
	memset(&request, 0, sizeof(request));
	gpu_reading_begin(&reading, realm, "Failed to execute 'mapAsync' on 'GPUBuffer'");
	status = gpu_reading_value(&reading, &gpu_map_mode, values[0], &request);
	if (status == 0)
		status = gpu_reading_value(&reading, &gpu_map_offset, values[1], &request);
	if (status == 0)
		status = gpu_reading_value(&reading, &gpu_map_size, values[2], &request);
	gpu_reading_end(&reading);
	if (status == 0)
		status = gpu_map_ask(realm, self, &request, result);
	if (status != 0)
		status = gpu_rejected_thrown(realm, status, result);

	/* Reports whether the promise waits or was rejected. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUBuffer.getMappedRange().
 */
int
gpu_buffer_mapped_range(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_map_request request;
	struct gpu_reading reading;
	struct gpu_body *body;
	vm_value values[2];
	vm_value self;
	size_t mark;
	unsigned index;
	int status;

	/* Only a buffer has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_BUFFER);
	if (body == NULL)
		return bind_throw_illegal(realm);

	/* Keeps the buffer and the arguments over their conversions. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	for (index = 0; index < 2U; index++) {
		values[index] = VM_VALUE_UNDEFINED;
		if (index < count)
			values[index] = args[index];
		vm_pin_argument(realm->heap, &values[index]);
	}

	/* The arguments, converted before the mapping is looked at. */
	memset(&request, 0, sizeof(request));
	gpu_reading_begin(&reading, realm, "Failed to execute 'getMappedRange' on 'GPUBuffer'");
	status = gpu_reading_value(&reading, &gpu_map_offset, values[0], &request);
	if (status == 0)
		status = gpu_reading_value(&reading, &gpu_map_size, values[1], &request);
	gpu_reading_end(&reading);
	if (status == 0)
		status = gpu_range_give(realm, body, &request, result);

	/* Reports the range or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUBuffer.unmap().
 */
int
gpu_buffer_unmap(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The mapping ends; the buffer stays. */
	status = gpu_buffer_end(realm, this_value, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: it is unmapped. */
	return 0;
}

/*
 * GPUBuffer.destroy(): unmapped, and its memory on the GPU given back.
 */
int
gpu_buffer_destroy(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The mapping ends, and the layer destroys the buffer. */
	status = gpu_buffer_end(realm, this_value, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: it is destroyed. */
	return 0;
}

/*
 * GPUQueue.writeBuffer(): the data as it is now goes with the command.
 */
int
gpu_queue_write_buffer_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_write_request request;
	struct gpu_reading reading;
	struct gpu_body *queue;
	struct gpu_body *buffer;
	unsigned char *bytes;
	vm_value values[5];
	vm_value self;
	size_t length;
	size_t mark;
	unsigned index;
	int is_data;
	int status;

	/* Only a queue has it, and it needs three arguments. */
	queue = gpu_body_of(this_value, GPU_OBJECT_QUEUE);
	if (queue == NULL)
		return bind_throw_illegal(realm);
	if (count < 3U)
		return vm_throw_type_error(realm, "Failed to execute 'writeBuffer' on 'GPUQueue': 3 arguments required.");

	/* Keeps the queue and the arguments over their conversions. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	for (index = 0; index < 5U; index++) {
		values[index] = VM_VALUE_UNDEFINED;
		if (index < count)
			values[index] = args[index];
		vm_pin_argument(realm->heap, &values[index]);
	}

	/* The arguments in their order: the buffer, the offset, the data, the data's offset and size. */
	memset(&request, 0, sizeof(request));
	buffer = gpu_body_of(values[0], GPU_OBJECT_BUFFER);
	if (buffer == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'writeBuffer' on 'GPUQueue': parameter 1 is not of type 'GPUBuffer'.");
		return vm_pin_return(realm->heap, mark, status);
	}
	gpu_reading_begin(&reading, realm, "Failed to execute 'writeBuffer' on 'GPUQueue'");
	status = gpu_reading_value(&reading, &gpu_write_offset, values[1], &request);
	is_data = 1;
	if (status == 0)
		is_data = js_typed_bytes(values[2], &bytes, &length);
	if (status == 0 && !is_data)
		status = vm_throw_type_error(realm, "Failed to execute 'writeBuffer' on 'GPUQueue': parameter 3 is not of type 'BufferSource'.");
	if (status == 0)
		status = gpu_reading_value(&reading, &gpu_write_data_offset, values[3], &request);
	if (status == 0)
		status = gpu_reading_value(&reading, &gpu_write_size, values[4], &request);
	gpu_reading_end(&reading);

	/* The write, with the data as it is after every conversion. */
	queue = gpu_body_of(self, GPU_OBJECT_QUEUE);
	buffer = gpu_body_of(values[0], GPU_OBJECT_BUFFER);
	if (status == 0)
		status = gpu_write_copy(realm, queue, buffer, &request, values[2]);
	if (status == 0)
		*result = VM_VALUE_UNDEFINED;

	/* Reports the write or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUQueue.onSubmittedWorkDone(): resolves when the work submitted before it
 * is over, or the GPU is lost.
 */
int
gpu_queue_work_done(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webgpu_command_promise command;
	const struct gpu_body *queue;
	const struct gpu_body *device;
	struct gpu_record *record;
	struct bind_window *window;
	struct gpu_window *held;
	uint64_t number;
	vm_value self;
	size_t mark;
	int full;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A this that is no queue rejects. */
	queue = gpu_body_of(this_value, GPU_OBJECT_QUEUE);
	if (queue == NULL) {
		status = bind_throw_illegal(realm);
		return gpu_rejected_thrown(realm, status, result);
	}

	/* A husk has no work to wait for. */
	device = gpu_device_of(queue);
	record = queue->record;
	window = queue->window;
	if (device == NULL || record == NULL || window == NULL || window->detached)
		return gpu_husk_rejected(realm, "OperationError", "Failed to execute 'onSubmittedWorkDone' on 'GPUQueue': The queue's window is gone.", result);

	/* A window waits for so many promises and no more. */
	held = window->webgpu;
	full = 0;
	if (held != NULL)
		full = gpu_wait_full(held);
	if (full)
		return gpu_husk_rejected(realm, "OperationError", "Failed to execute 'onSubmittedWorkDone' on 'GPUQueue': Too many promises are pending.", result);

	/* The layer answers once the work before this command is over. */
	number = webgpu_client_promise(record->client, WEBGPU_REPLY_DONE);
	if (number == 0U)
		return ENOMEM;
	memset(&command, 0, sizeof(command));
	command.device = (struct webgpu_device *)(void *)device->handle;
	command.promise = number;
	webgpu_client_put(record->client, WEBGPU_OP_QUEUE_DONE, &command, sizeof(command), NULL, 0U);
	gpu_queued(record);

	/* The promise, in the queue's realm. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	status = gpu_wait_add(window->realm, record, number, self, gpu_done_settle, result);
	if (status != 0)
		webgpu_client_settle(record->client, number);

	/* Reports whether the promise waits. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes the object of a buffer of a device, and its buffer in the layer when the device lives. */
static int
gpu_buffer_make(
	struct vm_realm *realm,
	vm_value self,
	const struct gpu_buffer_request *request,
	vm_value *result)
{
	struct gpu_buffer_values *values;
	struct gpu_body *device;
	struct gpu_body *body;
	struct gpu_record *record;
	vm_value label;
	vm_value object;
	size_t mark;
	int refused;
	int live;
	int status;

	/* A mapping at creation is in words. */
	if (request->mapped != 0U && request->size % 4U != 0U)
		return vm_throw_range_error(realm, "Failed to execute 'createBuffer' on 'GPUDevice': createBuffer failed, size is not a multiple of 4 for mappedAtCreation.");

	/* The dead buffers' memory goes before more is made. */
	device = gpu_body_of(self, GPU_OBJECT_DEVICE);
	live = device->record != NULL && device->handle != NULL && device->record->run != NULL;
	if (live)
		gpu_record_release_dead(device->record);

	/* The object, of the device's window, with its label; the device's value is read again after what may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &self);
	label = VM_VALUE_UNDEFINED;
	object = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &label);
	vm_pin_local(realm->heap, &object);
	status = gpu_text_string(realm, request->object.label.bytes, request->object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	values = calloc(1U, sizeof(*values));
	if (values == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	values->size = request->size;
	values->usage = request->usage;
	status = gpu_child_make(realm, self, GPU_OBJECT_BUFFER, NULL, label, &body, &object);
	if (status != 0) {
		free(values);
		return vm_pin_return(realm->heap, mark, status);
	}
	body->own = values;

	/* A buffer of a device that lives has a page side and a buffer in the layer; a body does not move. */
	record = body->record;
	refused = 0;
	status = 0;
	if (record != NULL && device->handle != NULL && record->run != NULL)
		status = gpu_buffer_start(record, device, body, request, &refused);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (refused) {
		status = vm_throw_range_error(realm, "Failed to execute 'createBuffer' on 'GPUDevice': createBuffer failed, the mapping cannot be allocated.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the buffer's object. */
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Makes the page side of a buffer and asks the layer for it.  0 or ENOMEM;
 * *refused is set when a mapping at creation cannot be had.
 */
static int
gpu_buffer_start(
	struct gpu_record *record,
	struct gpu_body *device,
	struct gpu_body *body,
	const struct gpu_buffer_request *request,
	int *refused)
{
	struct webgpu_buffer_descriptor descriptor;
	struct gpu_buffer_values *values;
	const struct gpu_device *own;
	struct gpu_buffer *state;
	struct webgpu_object *handle;
	int error;

	/* The page side and the handle. */
	values = body->own;
	own = device->own;
	state = calloc(1U, sizeof(*state));
	if (state == NULL)
		return ENOMEM;
	handle = webgpu_object_make(WEBGPU_KIND_BUFFER);
	if (handle == NULL) {
		free(state);
		return ENOMEM;
	}

	/* The client keeps the mapping, and the layer checks the rest. */
	memset(&descriptor, 0, sizeof(descriptor));
	descriptor.size = request->size;
	descriptor.usage = request->usage;
	descriptor.mapped = request->mapped;
	descriptor.label = request->object.label.bytes;
	error = webgpu_client_buffer_create(record->client, &state->client, (struct webgpu_buffer *)(void *)handle, (struct webgpu_device *)(void *)device->handle, own->token, &descriptor);
	if (error != 0) {
		webgpu_object_release(handle);
		free(state);
		*refused = 1;
		return 0;
	}

	/* The body has it from here on. */
	state->heap = record->heap;
	values->state = state;
	body->handle = handle;
	if (request->mapped != 0U)
		state->told = 1U;
	gpu_buffer_account(state);
	gpu_queued(record);

	/* Succeeded: the buffer is made. */
	return 0;
}

/* Asks for a map of a buffer, and makes its promise. */
static int
gpu_map_ask(
	struct vm_realm *realm,
	vm_value self,
	const struct gpu_map_request *request,
	vm_value *result)
{
	struct webgpu_client_unmapping unmapping;
	struct webgpu_command_buffer_name refuse;
	const struct gpu_body *body;
	const struct gpu_buffer_values *values;
	struct gpu_buffer *state;
	struct gpu_record *record;
	struct bind_window *window;
	struct gpu_window *held;
	uint64_t number;
	int full;
	int error;
	int status;

	/* A husk has no mapping to give. */
	body = gpu_body_of(self, GPU_OBJECT_BUFFER);
	values = body->own;
	state = values->state;
	record = body->record;
	window = body->window;
	if (state == NULL || record == NULL || window == NULL || window->detached)
		return gpu_husk_rejected(realm, "AbortError", "Failed to execute 'mapAsync' on 'GPUBuffer': The buffer's window is gone.", result);
	gpu_record_release_dead(record);

	/* One map at a time: the layer still hears of the refused one. */
	if (state->map != 0U) {
		memset(&refuse, 0, sizeof(refuse));
		refuse.buffer = state->client.handle;
		webgpu_client_put(record->client, WEBGPU_OP_BUFFER_MAP_REFUSE, &refuse, sizeof(refuse), NULL, 0U);
		gpu_queued(record);
		return gpu_husk_rejected(realm, "OperationError", "Failed to execute 'mapAsync' on 'GPUBuffer': A map is already pending.", result);
	}

	/* A window waits for so many promises and no more. */
	held = window->webgpu;
	full = 0;
	if (held != NULL)
		full = gpu_wait_full(held);
	if (full)
		return gpu_husk_rejected(realm, "OperationError", "Failed to execute 'mapAsync' on 'GPUBuffer': Too many promises are pending.", result);

	/* The client refuses a buffer that is mapped, and tells the layer. */
	error = webgpu_client_buffer_map(record->client, &state->client, request->mode, request->offset, request->size, request->sized, &number);
	if (error == EINVAL) {
		gpu_queued(record);
		return gpu_husk_rejected(realm, "OperationError", "Failed to execute 'mapAsync' on 'GPUBuffer': The buffer is mapped.", result);
	}
	if (error != 0)
		return error;

	/* The promise, which keeps the buffer until it is settled. */
	status = gpu_wait_add(window->realm, record, number, self, gpu_map_settle, result);
	if (status != 0) {
		unmapping.abort = gpu_unmapping_nothing_abort;
		unmapping.detach = gpu_unmapping_nothing_detach;
		unmapping.context = NULL;
		webgpu_client_buffer_unmap(record->client, &state->client, &unmapping);
		return status;
	}
	state->map = number;
	state->told = 0U;
	gpu_queued(record);

	/* Succeeded: the promise waits for the layer. */
	return 0;
}

/* The task of a map's answer. */
static int
gpu_map_settle(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	const struct gpu_body *body;
	const struct gpu_buffer_values *values;
	struct gpu_buffer *state;
	int status;

	/* The buffer's page side, which no longer waits. */
	body = gpu_body_of(subject, GPU_OBJECT_BUFFER);
	state = NULL;
	if (body != NULL) {
		values = body->own;
		state = values->state;
	}
	if (state != NULL)
		state->map = 0U;

	/* A map the GPU could not make. */
	if (event == NULL || state == NULL || event->error == WEBGPU_ERROR_INTERNAL) {
		status = gpu_reject_dom(realm, promise, "AbortError", "Failed to execute 'mapAsync' on 'GPUBuffer': The GPU was lost or the buffer is gone.");
		return status;
	}
	if (event->error != WEBGPU_ERROR_NONE) {
		status = gpu_reject_dom(realm, promise, "OperationError", "Failed to execute 'mapAsync' on 'GPUBuffer': The map was refused.");
		return status;
	}

	/* The page is told of the mapping, which getMappedRange gives from now on. */
	state->told = 1U;
	gpu_buffer_account(state);
	status = vm_promise_resolve(realm, promise, VM_VALUE_UNDEFINED);
	if (status != 0)
		return status;

	/* Succeeded: the buffer is mapped. */
	return 0;
}

/* Gives a range of a buffer's mapping as an ArrayBuffer over the client's memory. */
static int
gpu_range_give(
	struct vm_realm *realm,
	struct gpu_body *body,
	const struct gpu_map_request *request,
	vm_value *result)
{
	struct vm_object *array;
	const struct gpu_buffer_values *values;
	struct gpu_buffer *state;
	struct gpu_record *record;
	void *address;
	uint64_t length;
	vm_value parts;
	int error;
	int status;

	/* Only a mapping the page was told of gives ranges, and only so many. */
	values = body->own;
	state = values->state;
	record = body->record;
	if (state == NULL || record == NULL || !state->told || state->given >= GPU_RANGES_MOST) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'getMappedRange' on 'GPUBuffer': The buffer is not mapped.");
		return status;
	}

	/* The array that keeps the ArrayBuffers, made before the range is taken. */
	if (body->parts[GPU_OBJECT_BUFFER] == VM_VALUE_UNDEFINED) {
		array = vm_array_create(realm->heap, realm->array_prototype);
		if (array == NULL)
			return ENOMEM;
		parts = vm_value_cell(array);
		vm_write(realm->heap, &body->cell, &body->parts[GPU_OBJECT_BUFFER], parts);
	}

	/* The client finds the range and refuses one that overlaps another. */
	error = webgpu_client_buffer_range(record->client, &state->client, request->offset, request->size, request->sized, &address, &length);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0 || length > GPU_RANGE_LENGTH_MOST) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'getMappedRange' on 'GPUBuffer': The range is not of the mapping or overlaps another.");
		return status;
	}

	/* The ArrayBuffer over it. */
	status = gpu_range_keep(realm, body, address, (size_t)length, result);
	if (status != 0)
		return status;

	/* Succeeded: the range. */
	return 0;
}

/* Makes the ArrayBuffer of a range and keeps it with the buffer until the mapping ends. */
static int
gpu_range_keep(
	struct vm_realm *realm,
	struct gpu_body *body,
	unsigned char *address,
	size_t length,
	vm_value *result)
{
	const struct gpu_buffer_values *values;
	struct gpu_buffer *state;
	struct vm_realm *home;
	struct vm_object *array;
	vm_value range;
	vm_value key;
	size_t mark;
	int error;
	int status;

	/* The ArrayBuffer is of the buffer's realm. */
	values = body->own;
	state = values->state;
	home = realm;
	if (body->window != NULL)
		home = body->window->realm;

	/* Counted before the lend, whose end is told however soon the cell dies. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return ENOMEM;
	state->ranges++;
	wb_static_mutex_unlock(&webgpu_lock);
	mark = vm_pin_enter(realm->heap);
	range = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &range);
	status = js_typed_buffer_lend(home, address, length, gpu_range_done, state, &range);
	if (status != 0) {
		error = wb_static_mutex_lock(&webgpu_lock);
		if (error == 0) {
			state->ranges--;
			wb_static_mutex_unlock(&webgpu_lock);
		}
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A script cannot transfer it; only the buffer detaches it. */
	js_typed_buffer_hold(range);
	array = vm_object_of(body->parts[GPU_OBJECT_BUFFER]);
	key = vm_value_int32((int32_t)state->given);
	status = vm_object_define(realm->heap, array, key, range, VM_PROPERTY_DEFAULT);
	if (status != 0) {
		js_typed_detach(realm->heap, range);
		return vm_pin_return(realm->heap, mark, status);
	}
	state->given++;

	/* Succeeded: the range's ArrayBuffer. */
	*result = range;
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * The end of the cell of a range's ArrayBuffer; it may run in a collection,
 * and takes nothing from the heap.
 */
static void
gpu_range_done(
	void *context)
{
	struct gpu_buffer *state;
	struct gpu_kept *kept;
	size_t freed;
	size_t now;
	size_t ranges;
	uint8_t released;
	int error;

	/* One range less; the last one lets the memory that waited go. */
	state = context;
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	state->ranges--;
	ranges = state->ranges;
	released = state->released;
	kept = NULL;
	if (ranges == 0U) {
		kept = state->kept;
		state->kept = NULL;
	}
	wb_static_mutex_unlock(&webgpu_lock);
	if (ranges != 0U)
		return;

	/* The kept memory, and a released buffer's struct with it. */
	freed = gpu_kept_free(kept);
	if (released) {
		bind_external_tell(state->heap, &state->external, 0U);
		free(state);
		return;
	}
	now = 0U;
	if (state->external > freed)
		now = state->external - freed;
	bind_external_tell(state->heap, &state->external, now);
}

/* unmap() and destroy(), which also destroys the buffer in the layer. */
static int
gpu_buffer_end(
	struct vm_realm *realm,
	vm_value this_value,
	int destroy,
	vm_value *result)
{
	struct webgpu_client_unmapping unmapping;
	struct gpu_body *body;
	const struct gpu_buffer_values *values;
	struct gpu_buffer *state;
	struct gpu_record *record;
	struct gpu_window *held;
	int status;

	/* Only a buffer has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_BUFFER);
	if (body == NULL)
		return bind_throw_illegal(realm);
	*result = VM_VALUE_UNDEFINED;

	/* A husk has nothing to unmap. */
	values = body->own;
	state = values->state;
	record = body->record;
	if (state == NULL || record == NULL)
		return 0;
	held = NULL;
	if (body->window != NULL)
		held = body->window->webgpu;

	/* The ranges go first, then the client's mapping. */
	gpu_buffer_part(record, body, held);
	unmapping.abort = gpu_unmapping_nothing_abort;
	unmapping.detach = gpu_unmapping_nothing_detach;
	unmapping.context = NULL;
	if (destroy)
		webgpu_client_buffer_destroy(record->client, &state->client, &unmapping);
	else
		webgpu_client_buffer_unmap(record->client, &state->client, &unmapping);
	state->told = 0U;
	gpu_buffer_account(state);
	gpu_queued(record);

	/* The maps it cancelled reject now that the client is done with them. */
	if (held != NULL) {
		status = gpu_wait_reject_aborted(held);
		if (status != 0)
			return status;
	}

	/* Succeeded: the buffer is unmapped. */
	return 0;
}

/*
 * Makes a buffer's mapping safe to end: its pending map is cancelled, its
 * ranges are detached, and the memory they were over leaves the client, which
 * gets a copy of a mapping for writing.  Nothing here allocates in the heap.
 */
static void
gpu_buffer_part(
	struct gpu_record *record,
	struct gpu_body *body,
	struct gpu_window *held)
{
	const struct gpu_buffer_values *values;
	struct gpu_buffer *state;
	unsigned char *memory;
	unsigned char *copy;
	size_t bytes;
	size_t room;

	/* The buffer's page side. */
	values = body->own;
	state = values->state;
	if (state == NULL)
		return;

	/* The wait of a map is taken off, whether its answer came or not. */
	if (held != NULL && state->map != 0U)
		(void)gpu_wait_abort(held, record, state->map);
	state->map = 0U;
	state->told = 0U;

	/* A mapping no range was given of stays the client's. */
	if (state->given == 0U)
		return;
	gpu_buffer_detach(record, body, state);

	/* The client gets a copy of what is to be written; a read's memory is only let go. */
	memory = state->client.data;
	bytes = (size_t)state->client.map_size;
	copy = NULL;
	if (state->client.writes != 0U && memory != NULL) {
		room = bytes;
		if (room == 0U)
			room = 1U;
		copy = malloc(room);
		if (copy != NULL && bytes != 0U)
			memcpy(copy, memory, bytes);
	}
	state->client.data = copy;
	if (memory == NULL)
		return;
	gpu_buffer_retire(state, memory, bytes);

	/* Without the copy the write is lost, and so is the session. */
	if (state->client.writes != 0U && copy == NULL) {
		state->client.map_size = 0U;
		webgpu_client_fail(record->client);
	}
}

/* Detaches every ArrayBuffer of the present mapping and lets go of them. */
static void
gpu_buffer_detach(
	struct gpu_record *record,
	struct gpu_body *body,
	struct gpu_buffer *state)
{
	struct vm_property property;
	struct vm_object *array;
	vm_value key;
	size_t index;
	int found;

	/* Each one, by its place in the array. */
	array = vm_object_of(body->parts[GPU_OBJECT_BUFFER]);
	for (index = 0; index < state->given; index++) {
		key = vm_value_int32((int32_t)index);
		found = vm_object_get_own_ordinary(array, key, &property);
		if (found)
			js_typed_detach(record->heap, *property.value);
	}
	vm_write(record->heap, &body->cell, &body->parts[GPU_OBJECT_BUFFER], VM_VALUE_UNDEFINED);
	state->given = 0U;
}

/*
 * Lets memory a mapping left go at the end of the round, when no native
 * function has its address any more; past the heap's bound it waits for the
 * last ArrayBuffer of the buffer instead.
 */
static void
gpu_buffer_retire(
	struct gpu_buffer *state,
	void *memory,
	size_t bytes)
{
	int error;

	/* The heap's list. */
	error = vm_heap_free_later(state->heap, memory, bytes);
	if (error != 0)
		gpu_buffer_keep(state, memory, bytes);
}

/* Puts memory on a buffer's own list, which goes when no ArrayBuffer of the buffer is left. */
static void
gpu_buffer_keep(
	struct gpu_buffer *state,
	void *memory,
	size_t bytes)
{
	struct gpu_kept *node;
	int error;

	/* Without memory for the note the bytes are lost, never freed under a use. */
	node = malloc(sizeof(*node));
	if (node == NULL)
		return;
	node->memory = memory;
	node->bytes = bytes;
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0) {
		free(node);
		return;
	}
	node->next = state->kept;
	state->kept = node;
	wb_static_mutex_unlock(&webgpu_lock);
}

/* Frees a list of kept memory, and gives its bytes. */
static size_t
gpu_kept_free(
	struct gpu_kept *kept)
{
	struct gpu_kept *next;
	size_t bytes;

	/* Each note and its memory. */
	bytes = 0U;
	while (kept != NULL) {
		next = kept->next;
		bytes += kept->bytes;
		free(kept->memory);
		free(kept);
		kept = next;
	}

	/* Succeeded: how much went. */
	return bytes;
}

/* Tells the heap of the memory a buffer holds: its mapping and what waits. */
static void
gpu_buffer_account(
	struct gpu_buffer *state)
{
	const struct gpu_kept *kept;
	size_t bytes;
	int error;

	/* The mapping's memory. */
	bytes = 0U;
	if (state->client.mapped != 0U && state->client.data != NULL)
		bytes = (size_t)state->client.map_size;

	/* What waits for the last ArrayBuffer. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	for (kept = state->kept; kept != NULL; kept = kept->next)
		bytes += kept->bytes;
	wb_static_mutex_unlock(&webgpu_lock);
	bind_external_tell(state->heap, &state->external, bytes);
}

/*
 * Releases a buffer from its client.  A mapping whose ArrayBuffers live keeps
 * its memory with them; the struct goes when the last of them does.
 */
static void
gpu_buffer_release(
	struct gpu_record *record,
	struct gpu_buffer *state)
{
	size_t ranges;
	int error;

	/* Nobody can unmap it any more, so the memory is only kept, not copied. */
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	ranges = state->ranges;
	wb_static_mutex_unlock(&webgpu_lock);
	if (ranges != 0U && state->client.mapped != 0U && state->client.data != NULL) {
		gpu_buffer_keep(state, state->client.data, (size_t)state->client.map_size);
		state->client.data = NULL;
	}

	/* Out of the client, whose handle goes to the device. */
	webgpu_client_buffer_release(record->client, &state->client);
	error = wb_static_mutex_lock(&webgpu_lock);
	if (error != 0)
		return;
	state->released = 1U;
	ranges = state->ranges;
	wb_static_mutex_unlock(&webgpu_lock);

	/* Freed now, or by the end of the last ArrayBuffer. */
	if (ranges == 0U) {
		(void)gpu_kept_free(state->kept);
		bind_external_tell(state->heap, &state->external, 0U);
		free(state);
		return;
	}
	gpu_buffer_account(state);
}

/* The client's abort of a map: the wait is cancelled before the client is called. */
static void
gpu_unmapping_nothing_abort(
	void *context,
	uint64_t promise)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(promise);
}

/* The client's detach of a range: every range is detached before the client is called. */
static void
gpu_unmapping_nothing_detach(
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

/* Gives a promise rejected with a DOMException of the realm. */
static int
gpu_husk_rejected(
	struct vm_realm *realm,
	const char *name,
	const char *message,
	vm_value *result)
{
	int status;

	/* The exception, turned into the rejection. */
	status = bind_throw_dom(realm, name, message);
	status = gpu_rejected_thrown(realm, status, result);
	if (status != 0)
		return status;

	/* Succeeded: the rejected promise. */
	return 0;
}

/* Checks the range of writeBuffer's data and sends a copy of it. */
static int
gpu_write_copy(
	struct vm_realm *realm,
	struct gpu_body *queue,
	struct gpu_body *buffer,
	const struct gpu_write_request *request,
	vm_value data)
{
	struct webgpu_command_write_buffer command;
	const struct gpu_body *device;
	struct gpu_record *record;
	unsigned char *bytes;
	unsigned char *copy;
	size_t length;
	size_t element;
	size_t room;
	uint64_t elements;
	uint64_t contents;
	uint32_t view_length;
	int typed;
	int status;

	/* A husk queue sends nothing. */
	device = gpu_device_of(queue);
	record = queue->record;
	if (device == NULL || record == NULL)
		return 0;

	/* A husk buffer is ignored, and one of another origin's run is not the queue's to write. */
	if (buffer->handle == NULL)
		return 0;
	if (buffer->record_number != queue->record_number) {
		status = vm_throw_type_error(realm, "Failed to execute 'writeBuffer' on 'GPUQueue': The buffer is of another context.");
		return status;
	}

	/* The data's bytes and the size of its elements. */
	bytes = NULL;
	length = 0U;
	(void)js_typed_bytes(data, &bytes, &length);
	element = 1U;
	typed = js_typed_view_length(data, &view_length);
	if (typed && view_length != 0U)
		element = length / view_length;
	elements = length / element;

	/* The range within the data, and a multiple of 4 bytes. */
	if (request->data_offset > elements) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'writeBuffer' on 'GPUQueue': The data offset is past the data.");
		return status;
	}
	contents = elements - request->data_offset;
	if (request->sized != 0U)
		contents = request->size;
	if (contents > elements - request->data_offset) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'writeBuffer' on 'GPUQueue': The size is past the data.");
		return status;
	}
	if ((contents * element) % 4U != 0U) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'writeBuffer' on 'GPUQueue': The number of bytes to write is not a multiple of 4.");
		return status;
	}

	/* A copy of the bytes, which the command owns. */
	length = (size_t)contents * element;
	room = length;
	if (room == 0U)
		room = 1U;
	copy = malloc(room);
	if (copy == NULL) {
		status = vm_throw_range_error(realm, "Failed to execute 'writeBuffer' on 'GPUQueue': The data cannot be copied.");
		return status;
	}
	if (length != 0U)
		memcpy(copy, bytes + (size_t)request->data_offset * element, length);
	memset(&command, 0, sizeof(command));
	command.device = (struct webgpu_device *)(void *)device->handle;
	command.buffer = (struct webgpu_buffer *)(void *)buffer->handle;
	command.offset = request->offset;
	command.data.bytes = copy;
	command.data.size = length;
	webgpu_client_put(record->client, WEBGPU_OP_WRITE_BUFFER, &command, sizeof(command), NULL, 0U);
	gpu_queued(record);

	/* Succeeded: the write is queued. */
	return 0;
}

/* The task of the work's end, which resolves also when the GPU was lost. */
static int
gpu_done_settle(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	int status;

	UNUSED_PARAMETER(event);
	UNUSED_PARAMETER(subject);

	/* The answer carries nothing the page sees. */
	status = vm_promise_resolve(realm, promise, VM_VALUE_UNDEFINED);
	if (status != 0)
		return status;

	/* Succeeded: the promise is resolved. */
	return 0;
}
