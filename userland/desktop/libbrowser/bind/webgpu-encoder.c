/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The command encoders, compute passes and command buffers of WebGPU as a page
 * sees them, and the queue's submit.
 *
 * The layer keeps the state of each recorder and raises every error of its
 * rules, so an operation here only converts its arguments and queues its
 * command.  The conversions run the page's code, so the bodies and the handles
 * are looked at after them; from there to the command nothing runs script or
 * collects.  An object whose window went has no handle, and an operation on it
 * or with it does nothing; an object of another run is a TypeError.
 *
 * setBindGroup, setPipeline and dispatchWorkgroups are called thousands of times
 * a frame, so their arguments are taken straight from the values when those are
 * int32 numbers and objects already.
 */

#include "bind/webgpu-internal.h"

#include "js/builtin.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/* GPUCommandEncoderDescriptor and GPUCommandBufferDescriptor, which have the label alone. */
struct gpu_named_request {
	struct gpu_object_descriptor object;	/* first, as GPUObjectDescriptorBase */
};

/* GPUComputePassDescriptor. */
struct gpu_pass_request {
	struct gpu_object_descriptor object;	/* first */
	uint8_t timestamps;			/* timestampWrites was given, which no page can */
};

/* The numbers of copyBufferToBuffer and clearBuffer. */
struct gpu_transfer_request {
	uint64_t source_offset;
	uint64_t target_offset;			/* the offset of clearBuffer too */
	uint64_t size;
	uint8_t sized;				/* size was given */
};

/* The numbers of dispatchWorkgroups. */
struct gpu_dispatch_request {
	uint32_t count[3];
};

/* The numbers of setBindGroup, and the dynamic offsets it reads as a sequence. */
struct gpu_slot_request {
	uint32_t index;
	uint32_t length;			/* dynamicOffsetsDataLength */
	uint64_t start;				/* dynamicOffsetsDataStart */
	struct gpu_sequence offsets;		/* uint32_t */
};

/* The command buffers of a submit: the number of each kept one. */
struct gpu_submit_request {
	struct gpu_sequence buffers;		/* uint32_t */
};

static int gpu_read_timestamps(struct gpu_reading *reading, vm_value value, void *place);
static int gpu_read_commands(struct gpu_reading *reading, vm_value value, void *place);

/* The members of a dictionary that has none of its own. */
static const struct gpu_member gpu_no_members[] = {
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUCommandEncoderDescriptor. */
static const struct gpu_dictionary gpu_encoder_dictionary = { "GPUCommandEncoderDescriptor", gpu_no_members, sizeof(struct gpu_named_request), &gpu_object_dictionary };

/* GPUCommandBufferDescriptor. */
static const struct gpu_dictionary gpu_commands_dictionary = { "GPUCommandBufferDescriptor", gpu_no_members, sizeof(struct gpu_named_request), &gpu_object_dictionary };

/* The members of GPUComputePassDescriptor. */
static const struct gpu_member gpu_pass_members[] = {
	{ "timestampWrites", GPU_MEMBER_CUSTOM, 0, 0, offsetof(struct gpu_pass_request, timestamps), 0, 0U, NULL, NULL, NULL, gpu_read_timestamps },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUComputePassDescriptor. */
static const struct gpu_dictionary gpu_pass_dictionary = { "GPUComputePassDescriptor", gpu_pass_members, sizeof(struct gpu_pass_request), &gpu_object_dictionary };

/* The numbers of copyBufferToBuffer and clearBuffer, as arguments. */
static const struct gpu_member gpu_source_offset = { "sourceOffset", GPU_MEMBER_U64, 1, 0, offsetof(struct gpu_transfer_request, source_offset), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_target_offset = { "destinationOffset", GPU_MEMBER_U64, 1, 0, offsetof(struct gpu_transfer_request, target_offset), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_clear_offset = { "offset", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_transfer_request, target_offset), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_transfer_size = { "size", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_transfer_request, size), offsetof(struct gpu_transfer_request, sized), 0U, NULL, NULL, NULL, NULL };

/* The counts of dispatchWorkgroups, as arguments; y and z are 1 when left out. */
static const struct gpu_member gpu_dispatch_counts[3] = {
	{ "workgroupCountX", GPU_MEMBER_U32, 1, 0, offsetof(struct gpu_dispatch_request, count), 0, 0U, NULL, NULL, NULL, NULL },
	{ "workgroupCountY", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_dispatch_request, count) + sizeof(uint32_t), 0, 1U, NULL, NULL, NULL, NULL },
	{ "workgroupCountZ", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_dispatch_request, count) + 2U * sizeof(uint32_t), 0, 1U, NULL, NULL, NULL, NULL }
};

/* The offset of dispatchWorkgroupsIndirect, as an argument. */
static const struct gpu_member gpu_indirect_offset = { "indirectOffset", GPU_MEMBER_U64, 1, 0, offsetof(struct gpu_transfer_request, source_offset), 0, 0U, NULL, NULL, NULL, NULL };

/* One element of dynamicOffsets. */
static const struct gpu_member gpu_offset_element = { NULL, GPU_MEMBER_U32, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL };

/* The numbers of setBindGroup, as arguments. */
static const struct gpu_member gpu_slot_index = { "index", GPU_MEMBER_U32, 1, 0, offsetof(struct gpu_slot_request, index), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_slot_start = { "dynamicOffsetsDataStart", GPU_MEMBER_U64, 1, 0, offsetof(struct gpu_slot_request, start), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_slot_length = { "dynamicOffsetsDataLength", GPU_MEMBER_U32, 1, 0, offsetof(struct gpu_slot_request, length), 0, 0U, NULL, NULL, NULL, NULL };
static const struct gpu_member gpu_slot_offsets = { "dynamicOffsets", GPU_MEMBER_SEQUENCE, 0, 0, offsetof(struct gpu_slot_request, offsets), 0, 0U, NULL, NULL, &gpu_offset_element, NULL };

/* The size of an element of a sequence that keeps the number of an object. */
static const struct gpu_dictionary gpu_number_size = { "GPUCommandBuffer", gpu_no_members, sizeof(uint32_t), NULL };

/* One command buffer of a submit. */
static const struct gpu_member gpu_commands_element = { NULL, GPU_MEMBER_CUSTOM, 0, 0, 0, 0, 0U, NULL, &gpu_number_size, NULL, gpu_read_commands };

/* The argument of submit. */
static const struct gpu_member gpu_submit_buffers = { "commandBuffers", GPU_MEMBER_SEQUENCE, 1, 0, offsetof(struct gpu_submit_request, buffers), 0, 0U, NULL, NULL, &gpu_commands_element, NULL };

static int gpu_encoder_make(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);
static int gpu_recorder_live(const struct gpu_body *body);
static struct webgpu_object *gpu_new_handle(const struct gpu_body *owner, enum webgpu_kind kind);
static int gpu_argument_handle(struct vm_realm *realm, vm_value value, enum gpu_object_kind kind, const struct gpu_body *owner, const char *function, struct webgpu_object **handle, int *husk);
static int gpu_copy_read(struct vm_realm *realm, const vm_value *values, unsigned count, struct gpu_transfer_request *request, unsigned *target);
static int gpu_whole_argument(vm_value value, uint32_t *number);
static int gpu_slot_direct(const vm_value *args, unsigned count, const struct gpu_body *pass, uint32_t *index, struct webgpu_object **group, int *husk);
static int gpu_slot_read(struct vm_realm *realm, const vm_value *self, const vm_value *values, unsigned count);
static void gpu_slot_put(const struct gpu_body *pass, uint32_t index, struct webgpu_object *group, const uint32_t *offsets, uint32_t count);
static int gpu_dispatch_direct(const vm_value *args, unsigned count, struct gpu_dispatch_request *request);
static void gpu_dispatch_put(const struct gpu_body *pass, const struct gpu_dispatch_request *request);

/*
 * GPUDevice.createCommandEncoder().
 */
int
gpu_create_command_encoder(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_named_request request;
	int status;

	/* The descriptor, then the encoder. */
	status = gpu_create(realm, this_value, args, count, "Failed to execute 'createCommandEncoder' on 'GPUDevice'", &gpu_encoder_dictionary, &request, gpu_encoder_make, result);
	if (status != 0)
		return status;

	/* Succeeded: the encoder. */
	return 0;
}

/*
 * GPUCommandEncoder.beginComputePass().  A pass of an ended or locked encoder
 * is an object all the same, whose errors the layer raises.
 */
int
gpu_encoder_begin_compute_pass(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_pass_request request;
	struct gpu_reading reading;
	struct webgpu_command_compute_pass command;
	struct webgpu_tail tail;
	const struct gpu_body *encoder;
	struct gpu_body *made;
	struct webgpu_object *handle;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	vm_value asked;
	vm_value self;
	vm_value label;
	size_t mark;
	int live;
	int status;

	/* Only an encoder has it. */
	encoder = gpu_body_of(this_value, GPU_OBJECT_ENCODER);
	if (encoder == NULL)
		return bind_throw_illegal(realm);

	/* Keeps the encoder and the label over the descriptor's getters. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	label = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &self);
	vm_pin_local(realm->heap, &label);
	asked = VM_VALUE_UNDEFINED;
	if (count != 0U)
		asked = args[0];

	/* The descriptor, converted before the GPU is looked at. */
	gpu_reading_begin(&reading, realm, "Failed to execute 'beginComputePass' on 'GPUCommandEncoder'");
	status = gpu_reading_dictionary(&reading, &gpu_pass_dictionary, asked, &request);
	if (status == 0)
		status = gpu_text_string(realm, request.object.label.bytes, request.object.label.length, &label);

	/* The command, when the encoder lives. */
	handle = NULL;
	encoder = gpu_body_of(self, GPU_OBJECT_ENCODER);
	live = gpu_recorder_live(encoder);
	if (status == 0 && live)
		handle = gpu_new_handle(encoder, WEBGPU_KIND_COMPUTE_PASS);
	if (handle != NULL) {
		memset(&command, 0, sizeof(command));
		command.encoder = (struct webgpu_encoder *)(void *)encoder->handle;
		command.pass = (struct webgpu_compute_pass *)(void *)handle;
		webgpu_client_label_tail(&tail, request.object.label.bytes, copy, (uint32_t)offsetof(struct webgpu_command_compute_pass, label));
		webgpu_client_put(encoder->record->client, WEBGPU_OP_COMPUTE_PASS, &command, sizeof(command), &tail, 1U);
		gpu_queued(encoder->record);
	}
	gpu_reading_end(&reading);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The pass, of the encoder's device, which keeps its encoder. */
	encoder = gpu_body_of(self, GPU_OBJECT_ENCODER);
	status = gpu_child_make(realm, encoder->device, GPU_OBJECT_COMPUTE_PASS, handle, label, &made, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_write(realm->heap, &made->cell, &made->parts[GPU_OBJECT_ENCODER], self);

	/* Succeeded: the pass. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * GPUCommandEncoder.copyBufferToBuffer(), in either of its forms: three
 * arguments or fewer give the source and the destination, four or more their
 * offsets too.
 */
int
gpu_encoder_copy_buffer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_transfer_request request;
	struct webgpu_command_copy_buffer command;
	const struct gpu_body *encoder;
	struct webgpu_object *source;
	struct webgpu_object *target;
	vm_value values[5];
	vm_value self;
	unsigned target_place;
	unsigned index;
	size_t mark;
	int husk;
	int live;
	int status;

	/* Only an encoder has it, and it needs two buffers. */
	encoder = gpu_body_of(this_value, GPU_OBJECT_ENCODER);
	if (encoder == NULL)
		return bind_throw_illegal(realm);
	if (count < 2U)
		return vm_throw_type_error(realm, "Failed to execute 'copyBufferToBuffer' on 'GPUCommandEncoder': 2 arguments required.");

	/* Keeps the encoder and the arguments over their conversions. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	for (index = 0U; index < 5U; index++) {
		values[index] = VM_VALUE_UNDEFINED;
		if (index < count)
			values[index] = args[index];
		vm_pin_argument(realm->heap, &values[index]);
	}

	/* The arguments in their order; target_place says where the destination was. */
	memset(&request, 0, sizeof(request));
	target_place = 1U;
	status = gpu_copy_read(realm, values, count, &request, &target_place);

	/* The handles of the buffers, as they are after every conversion. */
	encoder = gpu_body_of(self, GPU_OBJECT_ENCODER);
	live = gpu_recorder_live(encoder);
	husk = 0;
	if (!live)
		husk = 1;
	source = NULL;
	target = NULL;
	if (status == 0 && live)
		status = gpu_argument_handle(realm, values[0], GPU_OBJECT_BUFFER, encoder, "Failed to execute 'copyBufferToBuffer' on 'GPUCommandEncoder'", &source, &husk);
	if (status == 0 && live)
		status = gpu_argument_handle(realm, values[target_place], GPU_OBJECT_BUFFER, encoder, "Failed to execute 'copyBufferToBuffer' on 'GPUCommandEncoder'", &target, &husk);

	/* The command, when everything it names lives. */
	if (status == 0 && !husk) {
		memset(&command, 0, sizeof(command));
		command.encoder = (struct webgpu_encoder *)(void *)encoder->handle;
		command.source = (struct webgpu_buffer *)(void *)source;
		command.target = (struct webgpu_buffer *)(void *)target;
		command.source_offset = request.source_offset;
		command.target_offset = request.target_offset;
		command.size = request.size;
		command.has_size = request.sized;
		webgpu_client_put(encoder->record->client, WEBGPU_OP_COPY_BUFFER, &command, sizeof(command), NULL, 0U);
		gpu_queued(encoder->record);
	}
	if (status == 0)
		*result = VM_VALUE_UNDEFINED;

	/* Reports the copy or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUCommandEncoder.clearBuffer().
 */
int
gpu_encoder_clear_buffer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_transfer_request request;
	struct webgpu_command_clear_buffer command;
	struct gpu_reading reading;
	const struct gpu_body *encoder;
	const struct gpu_body *buffer;
	struct webgpu_object *target;
	vm_value values[3];
	vm_value self;
	unsigned index;
	size_t mark;
	int husk;
	int live;
	int status;

	/* Only an encoder has it, and it needs the buffer. */
	encoder = gpu_body_of(this_value, GPU_OBJECT_ENCODER);
	if (encoder == NULL)
		return bind_throw_illegal(realm);
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute 'clearBuffer' on 'GPUCommandEncoder': 1 argument required.");

	/* Keeps the encoder and the arguments over their conversions. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	for (index = 0U; index < 3U; index++) {
		values[index] = VM_VALUE_UNDEFINED;
		if (index < count)
			values[index] = args[index];
		vm_pin_argument(realm->heap, &values[index]);
	}

	/* The buffer, then the offset and the size. */
	memset(&request, 0, sizeof(request));
	buffer = gpu_body_of(values[0], GPU_OBJECT_BUFFER);
	if (buffer == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'clearBuffer' on 'GPUCommandEncoder': parameter 1 is not of type 'GPUBuffer'.");
		return vm_pin_return(realm->heap, mark, status);
	}
	gpu_reading_begin(&reading, realm, "Failed to execute 'clearBuffer' on 'GPUCommandEncoder'");
	status = gpu_reading_value(&reading, &gpu_clear_offset, values[1], &request);
	if (status == 0)
		status = gpu_reading_value(&reading, &gpu_transfer_size, values[2], &request);
	gpu_reading_end(&reading);

	/* The command, when everything it names lives. */
	encoder = gpu_body_of(self, GPU_OBJECT_ENCODER);
	live = gpu_recorder_live(encoder);
	husk = 0;
	if (!live)
		husk = 1;
	target = NULL;
	if (status == 0 && live)
		status = gpu_argument_handle(realm, values[0], GPU_OBJECT_BUFFER, encoder, "Failed to execute 'clearBuffer' on 'GPUCommandEncoder'", &target, &husk);
	if (status == 0 && !husk) {
		memset(&command, 0, sizeof(command));
		command.encoder = (struct webgpu_encoder *)(void *)encoder->handle;
		command.target = (struct webgpu_buffer *)(void *)target;
		command.offset = request.target_offset;
		command.size = request.size;
		command.has_size = request.sized;
		webgpu_client_put(encoder->record->client, WEBGPU_OP_CLEAR_BUFFER, &command, sizeof(command), NULL, 0U);
		gpu_queued(encoder->record);
	}
	if (status == 0)
		*result = VM_VALUE_UNDEFINED;

	/* Reports the clear or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUCommandEncoder.finish().  An encoder that breaks a rule gives a command
 * buffer all the same, whose error the layer raises.
 */
int
gpu_encoder_finish(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_named_request request;
	struct gpu_reading reading;
	struct webgpu_command_finish command;
	struct webgpu_tail tail;
	const struct gpu_body *encoder;
	struct gpu_body *made;
	struct webgpu_object *handle;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	vm_value asked;
	vm_value self;
	vm_value label;
	size_t mark;
	int live;
	int status;

	/* Only an encoder has it. */
	encoder = gpu_body_of(this_value, GPU_OBJECT_ENCODER);
	if (encoder == NULL)
		return bind_throw_illegal(realm);

	/* Keeps the encoder and the label over the descriptor's getters. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	label = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &self);
	vm_pin_local(realm->heap, &label);
	asked = VM_VALUE_UNDEFINED;
	if (count != 0U)
		asked = args[0];

	/* The descriptor, converted before the GPU is looked at. */
	gpu_reading_begin(&reading, realm, "Failed to execute 'finish' on 'GPUCommandEncoder'");
	status = gpu_reading_dictionary(&reading, &gpu_commands_dictionary, asked, &request);
	if (status == 0)
		status = gpu_text_string(realm, request.object.label.bytes, request.object.label.length, &label);

	/* The command, when the encoder lives. */
	handle = NULL;
	encoder = gpu_body_of(self, GPU_OBJECT_ENCODER);
	live = gpu_recorder_live(encoder);
	if (status == 0 && live)
		handle = gpu_new_handle(encoder, WEBGPU_KIND_COMMANDS);
	if (handle != NULL) {
		memset(&command, 0, sizeof(command));
		command.encoder = (struct webgpu_encoder *)(void *)encoder->handle;
		command.commands = (struct webgpu_commands *)(void *)handle;
		webgpu_client_label_tail(&tail, request.object.label.bytes, copy, (uint32_t)offsetof(struct webgpu_command_finish, label));
		webgpu_client_put(encoder->record->client, WEBGPU_OP_ENCODER_FINISH, &command, sizeof(command), &tail, 1U);
		gpu_queued(encoder->record);
	}
	gpu_reading_end(&reading);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The command buffer, of the encoder's device. */
	encoder = gpu_body_of(self, GPU_OBJECT_ENCODER);
	status = gpu_child_make(realm, encoder->device, GPU_OBJECT_COMMANDS, handle, label, &made, result);

	/* Reports the command buffer or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUComputePassEncoder.setPipeline().
 */
int
gpu_pass_set_pipeline(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webgpu_command_compute_pipeline_set command;
	const struct gpu_body *pass;
	const struct gpu_body *pipeline;
	struct webgpu_object *handle;
	int husk;
	int live;
	int status;

	/* Only a pass has it, and it needs the pipeline; no conversion runs script. */
	pass = gpu_body_of(this_value, GPU_OBJECT_COMPUTE_PASS);
	if (pass == NULL)
		return bind_throw_illegal(realm);
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute 'setPipeline' on 'GPUComputePassEncoder': 1 argument required.");
	pipeline = gpu_body_of(args[0], GPU_OBJECT_COMPUTE_PIPELINE);
	if (pipeline == NULL)
		return vm_throw_type_error(realm, "Failed to execute 'setPipeline' on 'GPUComputePassEncoder': parameter 1 is not of type 'GPUComputePipeline'.");
	*result = VM_VALUE_UNDEFINED;

	/* The pipeline's handle, when the pass lives. */
	live = gpu_recorder_live(pass);
	if (!live)
		return 0;
	handle = NULL;
	husk = 0;
	status = gpu_argument_handle(realm, args[0], GPU_OBJECT_COMPUTE_PIPELINE, pass, "Failed to execute 'setPipeline' on 'GPUComputePassEncoder'", &handle, &husk);
	if (status != 0 || husk)
		return status;

	/* The command. */
	memset(&command, 0, sizeof(command));
	command.pass = (struct webgpu_compute_pass *)(void *)pass->handle;
	command.pipeline = (struct webgpu_compute_pipeline *)(void *)handle;
	webgpu_client_put(pass->record->client, WEBGPU_OP_COMPUTE_SET_PIPELINE, &command, sizeof(command), NULL, 0U);
	gpu_queued(pass->record);

	/* Succeeded: the pipeline is set. */
	return 0;
}

/*
 * GPUComputePassEncoder.setBindGroup(), in either of its forms: two or three
 * arguments give the dynamic offsets as a sequence, five or more as a part of
 * a Uint32Array.
 */
int
gpu_pass_set_bind_group(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *pass;
	struct webgpu_object *group;
	vm_value values[5];
	vm_value self;
	uint32_t slot;
	unsigned index;
	size_t mark;
	int direct;
	int husk;
	int live;
	int status;

	/* Only a pass has it, and it needs the index and the group; no overload takes four arguments. */
	pass = gpu_body_of(this_value, GPU_OBJECT_COMPUTE_PASS);
	if (pass == NULL)
		return bind_throw_illegal(realm);
	if (count < 2U)
		return vm_throw_type_error(realm, "Failed to execute 'setBindGroup' on 'GPUComputePassEncoder': 2 arguments required.");
	if (count == 4U)
		return vm_throw_type_error(realm, "Failed to execute 'setBindGroup' on 'GPUComputePassEncoder': Overload resolution failed.");
	*result = VM_VALUE_UNDEFINED;

	/* Numbers and objects already, without dynamic offsets: no reading, nothing that runs script. */
	group = NULL;
	husk = 0;
	direct = gpu_slot_direct(args, count, pass, &slot, &group, &husk);
	if (direct) {
		live = gpu_recorder_live(pass);
		if (live && !husk)
			gpu_slot_put(pass, slot, group, NULL, 0U);
		return 0;
	}

	/* Keeps the pass and the arguments over their conversions. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	for (index = 0U; index < 5U; index++) {
		values[index] = VM_VALUE_UNDEFINED;
		if (index < count)
			values[index] = args[index];
		vm_pin_argument(realm->heap, &values[index]);
	}
	status = gpu_slot_read(realm, &self, values, count);

	/* Reports the bind group set or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUComputePassEncoder.dispatchWorkgroups().
 */
int
gpu_pass_dispatch(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_dispatch_request request;
	struct gpu_reading reading;
	const struct gpu_body *pass;
	vm_value values[3];
	vm_value self;
	unsigned index;
	size_t mark;
	int direct;
	int live;
	int status;

	/* Only a pass has it, and it needs the count of x. */
	pass = gpu_body_of(this_value, GPU_OBJECT_COMPUTE_PASS);
	if (pass == NULL)
		return bind_throw_illegal(realm);
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute 'dispatchWorkgroups' on 'GPUComputePassEncoder': 1 argument required.");
	*result = VM_VALUE_UNDEFINED;

	/* Numbers already: no reading, nothing that runs script. */
	direct = gpu_dispatch_direct(args, count, &request);
	if (direct) {
		live = gpu_recorder_live(pass);
		if (live)
			gpu_dispatch_put(pass, &request);
		return 0;
	}

	/* Keeps the pass and the arguments over their conversions. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	for (index = 0U; index < 3U; index++) {
		values[index] = VM_VALUE_UNDEFINED;
		if (index < count)
			values[index] = args[index];
		vm_pin_argument(realm->heap, &values[index]);
	}

	/* Each count in turn. */
	memset(&request, 0, sizeof(request));
	gpu_reading_begin(&reading, realm, "Failed to execute 'dispatchWorkgroups' on 'GPUComputePassEncoder'");
	status = 0;
	for (index = 0U; index < 3U && status == 0; index++)
		status = gpu_reading_value(&reading, &gpu_dispatch_counts[index], values[index], &request);
	gpu_reading_end(&reading);

	/* The command, when the pass lives. */
	pass = gpu_body_of(self, GPU_OBJECT_COMPUTE_PASS);
	live = gpu_recorder_live(pass);
	if (status == 0 && live)
		gpu_dispatch_put(pass, &request);

	/* Reports the dispatch or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUComputePassEncoder.dispatchWorkgroupsIndirect().
 */
int
gpu_pass_dispatch_indirect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_transfer_request request;
	struct webgpu_command_dispatch_indirect command;
	struct gpu_reading reading;
	const struct gpu_body *pass;
	const struct gpu_body *buffer;
	struct webgpu_object *handle;
	vm_value values[2];
	vm_value self;
	unsigned index;
	size_t mark;
	int husk;
	int live;
	int status;

	/* Only a pass has it, and it needs the buffer and the offset. */
	pass = gpu_body_of(this_value, GPU_OBJECT_COMPUTE_PASS);
	if (pass == NULL)
		return bind_throw_illegal(realm);
	if (count < 2U)
		return vm_throw_type_error(realm, "Failed to execute 'dispatchWorkgroupsIndirect' on 'GPUComputePassEncoder': 2 arguments required.");

	/* Keeps the pass and the arguments over their conversions. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	for (index = 0U; index < 2U; index++) {
		values[index] = args[index];
		vm_pin_argument(realm->heap, &values[index]);
	}

	/* The buffer, then the offset. */
	memset(&request, 0, sizeof(request));
	buffer = gpu_body_of(values[0], GPU_OBJECT_BUFFER);
	if (buffer == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'dispatchWorkgroupsIndirect' on 'GPUComputePassEncoder': parameter 1 is not of type 'GPUBuffer'.");
		return vm_pin_return(realm->heap, mark, status);
	}
	gpu_reading_begin(&reading, realm, "Failed to execute 'dispatchWorkgroupsIndirect' on 'GPUComputePassEncoder'");
	status = gpu_reading_value(&reading, &gpu_indirect_offset, values[1], &request);
	gpu_reading_end(&reading);

	/* The command, when everything it names lives. */
	pass = gpu_body_of(self, GPU_OBJECT_COMPUTE_PASS);
	live = gpu_recorder_live(pass);
	husk = 0;
	if (!live)
		husk = 1;
	handle = NULL;
	if (status == 0 && live)
		status = gpu_argument_handle(realm, values[0], GPU_OBJECT_BUFFER, pass, "Failed to execute 'dispatchWorkgroupsIndirect' on 'GPUComputePassEncoder'", &handle, &husk);
	if (status == 0 && !husk) {
		memset(&command, 0, sizeof(command));
		command.pass = (struct webgpu_compute_pass *)(void *)pass->handle;
		command.buffer = (struct webgpu_buffer *)(void *)handle;
		command.offset = request.source_offset;
		webgpu_client_put(pass->record->client, WEBGPU_OP_DISPATCH_INDIRECT, &command, sizeof(command), NULL, 0U);
		gpu_queued(pass->record);
	}
	if (status == 0)
		*result = VM_VALUE_UNDEFINED;

	/* Reports the dispatch or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUComputePassEncoder.end().
 */
int
gpu_pass_end(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webgpu_command_compute_end command;
	const struct gpu_body *pass;
	int live;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a pass has it. */
	pass = gpu_body_of(this_value, GPU_OBJECT_COMPUTE_PASS);
	if (pass == NULL)
		return bind_throw_illegal(realm);
	*result = VM_VALUE_UNDEFINED;
	live = gpu_recorder_live(pass);
	if (!live)
		return 0;

	/* The layer unlocks the encoder. */
	memset(&command, 0, sizeof(command));
	command.pass = (struct webgpu_compute_pass *)(void *)pass->handle;
	webgpu_client_put(pass->record->client, WEBGPU_OP_COMPUTE_END, &command, sizeof(command), NULL, 0U);
	gpu_queued(pass->record);

	/* Succeeded: the pass is ended. */
	return 0;
}

/*
 * pushDebugGroup, popDebugGroup and insertDebugMarker of an encoder or a pass.
 * The layer keeps the depth of the groups; the labels have no effect.
 */
int
gpu_recorder_debug(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webgpu_command_debug command;
	const struct gpu_body *recorder;
	struct vm_string *string;
	enum gpu_object_kind kind;
	enum webgpu_op op;
	const char *member;
	vm_value value;
	vm_value self;
	size_t mark;
	int differs;
	int live;
	int status;

	/* The interface and the member the function was made for. */
	status = gpu_callee_kind(realm, &kind);
	if (status != 0)
		return status;
	status = gpu_callee_member(realm, &member);
	if (status != 0)
		return status;
	recorder = gpu_body_of(this_value, kind);
	if (recorder == NULL)
		return bind_throw_illegal(realm);

	/* The operation; a pop takes no label. */
	op = WEBGPU_OP_DEBUG_POP;
	differs = strcmp(member, "pushDebugGroup");
	if (differs == 0)
		op = WEBGPU_OP_DEBUG_PUSH;
	differs = strcmp(member, "insertDebugMarker");
	if (differs == 0)
		op = WEBGPU_OP_DEBUG_MARKER;
	if (op != WEBGPU_OP_DEBUG_POP && count < 1U)
		return vm_throw_type_error(realm, "Failed to execute a debug operation: 1 argument required.");

	/* Keeps the recorder over the label's conversion. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	status = 0;
	if (op != WEBGPU_OP_DEBUG_POP) {
		value = args[0];
		vm_pin_argument(realm->heap, &value);
		status = bind_to_string(realm, value, &string);
	}

	/* The command, when the recorder lives. */
	recorder = gpu_body_of(self, kind);
	live = gpu_recorder_live(recorder);
	if (status == 0 && live) {
		memset(&command, 0, sizeof(command));
		command.recorder = (struct webgpu_recorder *)(void *)recorder->handle;
		webgpu_client_put(recorder->record->client, op, &command, sizeof(command), NULL, 0U);
		gpu_queued(recorder->record);
	}
	if (status == 0)
		*result = VM_VALUE_UNDEFINED;

	/* Reports the operation or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUQueue.submit().  The layer checks the command buffers; a queue or a
 * command buffer whose window went submits nothing.
 */
int
gpu_queue_submit_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_submit_request request;
	struct gpu_reading reading;
	struct webgpu_command_submit command;
	struct webgpu_commands **commands;
	struct webgpu_tail tail;
	const struct gpu_body *queue;
	const struct gpu_body *device;
	struct webgpu_object *handle;
	const unsigned char *items;
	vm_value buffers;
	vm_value self;
	uint32_t number;
	uint32_t index;
	size_t mark;
	int husk;
	int status;

	/* Only a queue has it, and it needs the command buffers. */
	queue = gpu_body_of(this_value, GPU_OBJECT_QUEUE);
	if (queue == NULL)
		return bind_throw_illegal(realm);
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute 'submit' on 'GPUQueue': 1 argument required.");

	/* Keeps the queue over the iteration of the command buffers. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	buffers = args[0];
	vm_pin_argument(realm->heap, &self);
	vm_pin_argument(realm->heap, &buffers);
	memset(&request, 0, sizeof(request));
	gpu_reading_begin(&reading, realm, "Failed to execute 'submit' on 'GPUQueue'");
	status = gpu_reading_value(&reading, &gpu_submit_buffers, buffers, &request);

	/* The handles, as they are after the iteration; a husk submits nothing. */
	queue = gpu_body_of(self, GPU_OBJECT_QUEUE);
	device = gpu_device_of(queue);
	husk = 0;
	if (device == NULL || queue->record == NULL || queue->record->run == NULL)
		husk = 1;
	commands = NULL;
	if (status == 0 && !husk && request.buffers.count != 0U) {
		commands = gpu_reading_memory(&reading, (size_t)request.buffers.count * sizeof(*commands));
		if (commands == NULL)
			status = ENOMEM;
	}
	items = request.buffers.items;
	for (index = 0U; status == 0 && !husk && index < request.buffers.count; index++) {
		memcpy(&number, items + (size_t)index * sizeof(number), sizeof(number));
		handle = NULL;
		status = gpu_taken(&reading, number, GPU_OBJECT_COMMANDS, device, &handle, &husk);
		commands[index] = (struct webgpu_commands *)(void *)handle;
	}

	/* The command, which flushes by itself. */
	if (status == 0 && !husk) {
		memset(&command, 0, sizeof(command));
		command.device = (struct webgpu_device *)(void *)device->handle;
		command.count = request.buffers.count;
		tail.bytes = commands;
		tail.size = (size_t)request.buffers.count * sizeof(*commands);
		tail.place = (uint32_t)offsetof(struct webgpu_command_submit, commands);
		webgpu_client_put(queue->record->client, WEBGPU_OP_SUBMIT, &command, sizeof(command), &tail, 1U);
		gpu_queued(queue->record);
	}
	gpu_reading_end(&reading);
	if (status == 0)
		*result = VM_VALUE_UNDEFINED;

	/* Reports the submit or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes a command encoder of a device. */
static int
gpu_encoder_make(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value device,
	const void *request,
	vm_value *result)
{
	const struct gpu_named_request *encoder;
	struct webgpu_command_encoder command;
	struct webgpu_tail tail;
	struct gpu_body *live;
	struct gpu_body *made;
	struct webgpu_object *handle;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	vm_value label;
	size_t mark;
	int status;

	UNUSED_PARAMETER(reading);
	encoder = request;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &device);
	label = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &label);
	status = gpu_text_string(realm, encoder->object.label.bytes, encoder->object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The command, when the device lives. */
	live = gpu_live_device(device);
	handle = NULL;
	if (live != NULL)
		handle = gpu_new_handle(live, WEBGPU_KIND_ENCODER);
	if (handle != NULL) {
		memset(&command, 0, sizeof(command));
		command.device = (struct webgpu_device *)(void *)live->handle;
		command.encoder = (struct webgpu_encoder *)(void *)handle;
		webgpu_client_label_tail(&tail, encoder->object.label.bytes, copy, (uint32_t)offsetof(struct webgpu_command_encoder, label));
		webgpu_client_put(live->record->client, WEBGPU_OP_ENCODER, &command, sizeof(command), &tail, 1U);
		gpu_queued(live->record);
	}

	/* The object, of the device. */
	status = gpu_child_make(realm, device, GPU_OBJECT_ENCODER, handle, label, &made, result);

	/* Reports the encoder or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Tells whether commands of an object may be queued: it has a run and a handle. */
static int
gpu_recorder_live(
	const struct gpu_body *body)
{
	/* A husk, or an object whose handle could not be made. */
	if (body == NULL || body->record == NULL || body->handle == NULL)
		return 0;
	if (body->record->run == NULL)
		return 0;

	/* Succeeded: it takes commands. */
	return 1;
}

/* Makes the handle of a new object of owner's run; without memory the run's client fails and there is none. */
static struct webgpu_object *
gpu_new_handle(
	const struct gpu_body *owner,
	enum webgpu_kind kind)
{
	struct webgpu_object *handle;

	/* The command about to be queued names it. */
	handle = webgpu_object_make(kind);
	if (handle == NULL)
		webgpu_client_fail(owner->record->client);

	/* Succeeded, or NULL with the client failed. */
	return handle;
}

/*
 * Gives the handle of an argument's object for a command of owner's run; *husk
 * is set for one with none.  A TypeError for one of another run.  The caller
 * has checked that the value is of the kind.
 */
static int
gpu_argument_handle(
	struct vm_realm *realm,
	vm_value value,
	enum gpu_object_kind kind,
	const struct gpu_body *owner,
	const char *function,
	struct webgpu_object **handle,
	int *husk)
{
	struct gpu_reading reading;
	const struct gpu_body *body;
	int status;

	/* The body of the value. */
	body = gpu_body_of(value, kind);
	if (body == NULL) {
		*husk = 1;
		return 0;
	}

	/* A name of another run cannot go into this one. */
	if (body->record_number != 0U && body->record_number != owner->record_number) {
		gpu_reading_begin(&reading, realm, function);
		status = gpu_reading_refuse(&reading, "an argument is of another GPU");
		gpu_reading_end(&reading);
		return status;
	}

	/* A husk has no handle to give. */
	if (body->record == NULL || body->handle == NULL) {
		*husk = 1;
		return 0;
	}
	*handle = body->handle;

	/* Succeeded: the handle. */
	return 0;
}

/*
 * Reads the arguments of copyBufferToBuffer in the order WebIDL converts them;
 * *target is the place of the destination among them.
 */
static int
gpu_copy_read(
	struct vm_realm *realm,
	const vm_value *values,
	unsigned count,
	struct gpu_transfer_request *request,
	unsigned *target)
{
	struct gpu_reading reading;
	const struct gpu_body *body;
	unsigned offsets;
	int status;

	/* Four arguments or more are the form with offsets. */
	offsets = 0U;
	if (count >= 4U)
		offsets = 1U;
	*target = 1U + offsets;

	/* The source. */
	body = gpu_body_of(values[0], GPU_OBJECT_BUFFER);
	if (body == NULL)
		return vm_throw_type_error(realm, "Failed to execute 'copyBufferToBuffer' on 'GPUCommandEncoder': parameter 1 is not of type 'GPUBuffer'.");

	/* Its offset, then the destination, its offset and the size. */
	gpu_reading_begin(&reading, realm, "Failed to execute 'copyBufferToBuffer' on 'GPUCommandEncoder'");
	status = 0;
	if (offsets != 0U)
		status = gpu_reading_value(&reading, &gpu_source_offset, values[1], request);
	if (status == 0) {
		body = gpu_body_of(values[*target], GPU_OBJECT_BUFFER);
		if (body == NULL)
			status = gpu_reading_refuse(&reading, "destination is not a GPUBuffer");
	}
	if (status == 0 && offsets != 0U)
		status = gpu_reading_value(&reading, &gpu_target_offset, values[3], request);
	if (status == 0)
		status = gpu_reading_value(&reading, &gpu_transfer_size, values[*target + 1U + offsets], request);
	gpu_reading_end(&reading);

	/* Reports the numbers or why they could not be read. */
	return status;
}

/* Gives the value of an int32 number that is not negative, which needs no conversion; 0 for any other value. */
static int
gpu_whole_argument(
	vm_value value,
	uint32_t *number)
{
	int32_t whole;
	int integer;

	/* An int32 that is not negative is what EnforceRange would give. */
	integer = vm_value_is_int32(value);
	if (!integer)
		return 0;
	whole = vm_value_as_int32(value);
	if (whole < 0)
		return 0;
	*number = (uint32_t)whole;

	/* Succeeded: the number. */
	return 1;
}

/*
 * Takes the arguments of setBindGroup without dynamic offsets when the index is
 * a number already and the group a GPUBindGroup or null; 0 when they need the
 * reading.
 */
static int
gpu_slot_direct(
	const vm_value *args,
	unsigned count,
	const struct gpu_body *pass,
	uint32_t *index,
	struct webgpu_object **group,
	int *husk)
{
	const struct gpu_body *body;
	int whole;

	/* No dynamic offsets and a number as the index. */
	if (count > 3U || (count == 3U && args[2] != VM_VALUE_UNDEFINED))
		return 0;
	whole = gpu_whole_argument(args[0], index);
	if (!whole)
		return 0;

	/* Null clears the slot. */
	if (args[1] == VM_VALUE_NULL || args[1] == VM_VALUE_UNDEFINED)
		return 1;

	/* A group of this run; another run's is left to the reading, which refuses it. */
	body = gpu_body_of(args[1], GPU_OBJECT_GROUP);
	if (body == NULL)
		return 0;
	if (body->record_number != 0U && body->record_number != pass->record_number)
		return 0;
	if (body->record == NULL || body->handle == NULL)
		*husk = 1;
	*group = body->handle;

	/* Succeeded: the arguments are taken. */
	return 1;
}

/*
 * Reads the arguments of setBindGroup in either form, and queues its command.
 * self and the values are slots the caller has pinned.
 */
static int
gpu_slot_read(
	struct vm_realm *realm,
	const vm_value *self,
	const vm_value *values,
	unsigned count)
{
	struct gpu_slot_request request;
	struct gpu_reading reading;
	const struct gpu_body *pass;
	const struct gpu_body *body;
	struct webgpu_object *group;
	const void *elements;
	const uint32_t *offsets;
	size_t length;
	uint32_t taken;
	int clearing;
	int typed;
	int husk;
	int live;
	int status;

	/* The index, then the group or null. */
	memset(&request, 0, sizeof(request));
	gpu_reading_begin(&reading, realm, "Failed to execute 'setBindGroup' on 'GPUComputePassEncoder'");
	status = gpu_reading_value(&reading, &gpu_slot_index, values[0], &request);
	clearing = 0;
	if (values[1] == VM_VALUE_NULL || values[1] == VM_VALUE_UNDEFINED)
		clearing = 1;
	if (status == 0 && !clearing) {
		body = gpu_body_of(values[1], GPU_OBJECT_GROUP);
		if (body == NULL)
			status = gpu_reading_refuse(&reading, "bindGroup is not a GPUBindGroup");
	}

	/* The dynamic offsets: a sequence, or a part of a Uint32Array. */
	if (status == 0 && count < 5U)
		status = gpu_reading_value(&reading, &gpu_slot_offsets, values[2], &request);
	if (status == 0 && count >= 5U) {
		typed = js_typed_elements(values[2], JS_TYPED_UINT32, &elements, &length);
		if (!typed)
			status = gpu_reading_refuse(&reading, "dynamicOffsetsData is not a Uint32Array");
		if (status == 0)
			status = gpu_reading_value(&reading, &gpu_slot_start, values[3], &request);
		if (status == 0)
			status = gpu_reading_value(&reading, &gpu_slot_length, values[4], &request);
	}

	/* The part of the array as it is after every conversion, whose range must be inside it. */
	offsets = request.offsets.items;
	taken = request.offsets.count;
	if (status == 0 && count >= 5U) {
		(void)js_typed_elements(values[2], JS_TYPED_UINT32, &elements, &length);
		if (request.start > length || request.length > length - request.start) {
			status = vm_throw_range_error(realm, "Failed to execute 'setBindGroup' on 'GPUComputePassEncoder': The dynamic offsets are outside the array.");
		} else {
			offsets = (const uint32_t *)elements + request.start;
			taken = request.length;
		}
	}

	/* No layout takes so many offsets, so more are left out for the layer to refuse the count. */
	if (taken > GPU_SEQUENCE_MOST)
		taken = GPU_SEQUENCE_MOST;

	/* The command, when everything it names lives. */
	pass = gpu_body_of(*self, GPU_OBJECT_COMPUTE_PASS);
	live = gpu_recorder_live(pass);
	husk = 0;
	if (!live)
		husk = 1;
	group = NULL;
	if (status == 0 && live && !clearing)
		status = gpu_argument_handle(realm, values[1], GPU_OBJECT_GROUP, pass, "Failed to execute 'setBindGroup' on 'GPUComputePassEncoder'", &group, &husk);
	if (status == 0 && !husk)
		gpu_slot_put(pass, request.index, group, offsets, taken);
	gpu_reading_end(&reading);

	/* Reports the bind group set or why there is none. */
	return status;
}

/* Queues setBindGroup of a live pass: group NULL clears the slot, and the offsets are a tail. */
static void
gpu_slot_put(
	const struct gpu_body *pass,
	uint32_t index,
	struct webgpu_object *group,
	const uint32_t *offsets,
	uint32_t count)
{
	struct webgpu_command_compute_group command;
	struct webgpu_tail tail;

	/* The command, with the offsets as its tail. */
	memset(&command, 0, sizeof(command));
	command.pass = (struct webgpu_compute_pass *)(void *)pass->handle;
	command.group = (struct webgpu_group *)(void *)group;
	command.index = index;
	command.count = count;
	tail.bytes = offsets;
	tail.size = (size_t)count * sizeof(*offsets);
	tail.place = (uint32_t)offsetof(struct webgpu_command_compute_group, offsets);
	webgpu_client_put(pass->record->client, WEBGPU_OP_COMPUTE_SET_GROUP, &command, sizeof(command), &tail, 1U);
	gpu_queued(pass->record);
}

/* Takes the arguments of dispatchWorkgroups when they are numbers already; 0 when they need the reading. */
static int
gpu_dispatch_direct(
	const vm_value *args,
	unsigned count,
	struct gpu_dispatch_request *request)
{
	unsigned index;
	int whole;

	/* y and z are 1 when left out or undefined. */
	request->count[0] = 1U;
	request->count[1] = 1U;
	request->count[2] = 1U;
	for (index = 0U; index < count && index < 3U; index++) {
		if (index != 0U && args[index] == VM_VALUE_UNDEFINED)
			continue;
		whole = gpu_whole_argument(args[index], &request->count[index]);
		if (!whole)
			return 0;
	}

	/* Succeeded: the counts are taken. */
	return 1;
}

/* Queues dispatchWorkgroups of a live pass. */
static void
gpu_dispatch_put(
	const struct gpu_body *pass,
	const struct gpu_dispatch_request *request)
{
	struct webgpu_command_dispatch command;

	/* The command of the three counts. */
	memset(&command, 0, sizeof(command));
	command.pass = (struct webgpu_compute_pass *)(void *)pass->handle;
	command.count[0] = request->count[0];
	command.count[1] = request->count[1];
	command.count[2] = request->count[2];
	webgpu_client_put(pass->record->client, WEBGPU_OP_DISPATCH, &command, sizeof(command), NULL, 0U);
	gpu_queued(pass->record);
}

/* GPUComputePassTimestampWrites, whose querySet no page can have: there is no GPUQuerySet. */
static int
gpu_read_timestamps(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	int status;

	UNUSED_PARAMETER(value);
	UNUSED_PARAMETER(place);

	/* Any value given is refused. */
	status = gpu_reading_refuse(reading, "names a GPUQuerySet, which there is none of");

	/* Reports the refusal. */
	return status;
}

/* One GPUCommandBuffer of submit, kept by its number. */
static int
gpu_read_commands(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	int status;

	/* The number stands for the command buffer until the handles are taken. */
	status = gpu_keep_object(reading, value, GPU_OBJECT_COMMANDS, "is not a GPUCommandBuffer", place);

	/* Reports what keeping it did. */
	return status;
}
