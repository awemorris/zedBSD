/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL program objects: SPIR-V IL compilation, native binary save/load,
 * and Vulkan native pipeline creation.
 */

#include "ocl-internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void ocl_program_clear_kernels(cl_program prog);
static cl_int ocl_program_pack_binary(cl_program prog);
static cl_int ocl_program_unpack_binary(cl_program prog, const uint8_t *data, size_t len);

/* Destroys all compiled pipelines and kernel blobs held by a program. */
static void
ocl_program_clear_kernels(
	cl_program prog)
{
	cl_context ctx;
	uint32_t index;

	ctx = prog->context;
	for (index = 0U; index < prog->kernel_count; index++) {
		if (prog->kernels[index].pipeline != VK_NULL_HANDLE) {
			pthread_mutex_lock(&ctx->lock);
			vkDestroyPipeline(ctx->vk_device, prog->kernels[index].pipeline, NULL);
			pthread_mutex_unlock(&ctx->lock);
			prog->kernels[index].pipeline = VK_NULL_HANDLE;
		}
		free(prog->kernels[index].blob);
		prog->kernels[index].blob = NULL;
		prog->kernels[index].blob_bytes = 0U;
	}
	prog->kernel_count = 0U;
}

/* Serializes all compiled kernels of prog into the OCLB binary cache format. */
static cl_int
ocl_program_pack_binary(
	cl_program prog)
{
	struct ocl_bin_header hdr;
	struct ocl_bin_entry *entries;
	const struct gpu_native_properties *props;
	uint8_t *buf;
	size_t header_bytes;
	size_t entries_bytes;
	size_t offset;
	size_t total;
	uint32_t index;

	props = &prog->context->device->native_props;
	header_bytes = sizeof(hdr);
	entries_bytes = (size_t)prog->kernel_count * sizeof(*entries);
	offset = (header_bytes + entries_bytes + 63U) & ~(size_t)63U;

	total = offset;
	for (index = 0U; index < prog->kernel_count; index++) {
		size_t aligned;

		aligned = (prog->kernels[index].blob_bytes + 63U) & ~(size_t)63U;
		if (total + aligned < total || total + aligned > (size_t)UINT32_MAX)
			return CL_OUT_OF_HOST_MEMORY;
		total += aligned;
	}

	buf = calloc(1U, total);
	if (buf == NULL)
		return CL_OUT_OF_HOST_MEMORY;

	memset(&hdr, 0, sizeof(hdr));
	hdr.magic = OCL_BIN_MAGIC;
	hdr.version = OCL_BIN_VERSION;
	hdr.isa_family = props->isa_family;
	hdr.isa_version = props->isa_version;
	hdr.abi_version = props->abi_version;
	hdr.kernel_count = prog->kernel_count;
	hdr.total_bytes = (uint32_t)total;
	memcpy(buf, &hdr, sizeof(hdr));

	entries = (struct ocl_bin_entry *)(void *)(buf + header_bytes);
	for (index = 0U; index < prog->kernel_count; index++) {
		entries[index].info = prog->kernels[index].info;
		entries[index].blob_offset = (uint32_t)offset;
		entries[index].blob_bytes = (uint32_t)prog->kernels[index].blob_bytes;
		memcpy(buf + offset, prog->kernels[index].blob, prog->kernels[index].blob_bytes);
		offset += (prog->kernels[index].blob_bytes + 63U) & ~(size_t)63U;
	}

	free(prog->binary);
	prog->binary = buf;
	prog->binary_bytes = total;
	return CL_SUCCESS;
}

/* Validates and unpacks an OCLB binary against the context device's ISA/ABI. */
static cl_int
ocl_program_unpack_binary(
	cl_program prog,
	const uint8_t *data,
	size_t len)
{
	struct ocl_bin_header hdr;
	const struct gpu_native_properties *props;
	size_t entries_end;
	uint32_t index;

	if (len < sizeof(hdr))
		return CL_INVALID_BINARY;
	memcpy(&hdr, data, sizeof(hdr));

	props = &prog->context->device->native_props;
	if (hdr.magic != OCL_BIN_MAGIC ||
	    hdr.version != OCL_BIN_VERSION ||
	    hdr.reserved != 0U ||
	    hdr.isa_family != props->isa_family ||
	    hdr.isa_version != props->isa_version ||
	    hdr.abi_version != props->abi_version ||
	    hdr.kernel_count == 0U ||
	    hdr.kernel_count > OCL_MAX_KERNELS ||
	    (size_t)hdr.total_bytes != len)
		return CL_INVALID_BINARY;

	entries_end = sizeof(hdr) + (size_t)hdr.kernel_count * sizeof(struct ocl_bin_entry);
	if (entries_end > len)
		return CL_INVALID_BINARY;

	for (index = 0U; index < hdr.kernel_count; index++) {
		struct ocl_bin_entry entry;
		uint8_t *copy;

		memcpy(&entry, data + sizeof(hdr) + (size_t)index * sizeof(entry), sizeof(entry));
		if (entry.blob_bytes == 0U ||
		    entry.blob_offset < entries_end ||
		    (uint64_t)entry.blob_offset + (uint64_t)entry.blob_bytes > (uint64_t)len ||
		    entry.info.arg_count > OCL_FRONT_MAX_ARGS ||
		    entry.info.push_bytes > props->max_push_bytes) {
			ocl_program_clear_kernels(prog);
			return CL_INVALID_BINARY;
		}
		entry.info.name[OCL_FRONT_NAME_MAX - 1U] = '\0';

		copy = malloc(entry.blob_bytes);
		if (copy == NULL) {
			ocl_program_clear_kernels(prog);
			return CL_OUT_OF_HOST_MEMORY;
		}
		memcpy(copy, data + entry.blob_offset, entry.blob_bytes);
		prog->kernels[index].info = entry.info;
		prog->kernels[index].blob = copy;
		prog->kernels[index].blob_bytes = entry.blob_bytes;
		prog->kernels[index].pipeline = VK_NULL_HANDLE;
		prog->kernel_count = index + 1U;
	}

	prog->binary = malloc(len);
	if (prog->binary == NULL) {
		ocl_program_clear_kernels(prog);
		return CL_OUT_OF_HOST_MEMORY;
	}
	memcpy(prog->binary, data, len);
	prog->binary_bytes = len;
	return CL_SUCCESS;
}

CL_API_ENTRY cl_program CL_API_CALL
clCreateProgramWithIL(
	cl_context context,
	const void *il,
	size_t length,
	cl_int *errcode_ret)
{
	cl_program prog;

	if (context == NULL || context->magic != OCL_MAGIC_CONTEXT) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_CONTEXT;
		return NULL;
	}
	if (il == NULL || length == 0U || (length % 4U) != 0U) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_VALUE;
		return NULL;
	}

	prog = calloc(1U, sizeof(*prog));
	if (prog == NULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_OUT_OF_HOST_MEMORY;
		return NULL;
	}
	prog->il_words = malloc(length);
	if (prog->il_words == NULL) {
		free(prog);
		if (errcode_ret != NULL)
			*errcode_ret = CL_OUT_OF_HOST_MEMORY;
		return NULL;
	}
	memcpy(prog->il_words, il, length);

	prog->magic = OCL_MAGIC_PROGRAM;
	prog->refcount = 1U;
	prog->context = context;
	prog->il_word_count = length / 4U;
	prog->build_status = CL_BUILD_NONE;
	pthread_mutex_init(&prog->lock, NULL);
	(void)clRetainContext(context);

	if (errcode_ret != NULL)
		*errcode_ret = CL_SUCCESS;
	return prog;
}

CL_API_ENTRY cl_program CL_API_CALL
clCreateProgramWithBinary(
	cl_context context,
	cl_uint num_devices,
	const cl_device_id *device_list,
	const size_t *lengths,
	const unsigned char **binaries,
	cl_int *binary_status,
	cl_int *errcode_ret)
{
	cl_program prog;
	cl_int err;

	if (context == NULL || context->magic != OCL_MAGIC_CONTEXT) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_CONTEXT;
		return NULL;
	}
	if (device_list == NULL || num_devices == 0U || lengths == NULL || binaries == NULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_VALUE;
		return NULL;
	}
	if (num_devices != 1U || device_list[0] != context->device) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_DEVICE;
		return NULL;
	}
	if (lengths[0] == 0U || binaries[0] == NULL) {
		if (binary_status != NULL)
			binary_status[0] = CL_INVALID_VALUE;
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_VALUE;
		return NULL;
	}

	prog = calloc(1U, sizeof(*prog));
	if (prog == NULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_OUT_OF_HOST_MEMORY;
		return NULL;
	}
	prog->magic = OCL_MAGIC_PROGRAM;
	prog->refcount = 1U;
	prog->context = context;
	prog->build_status = CL_BUILD_NONE;
	pthread_mutex_init(&prog->lock, NULL);

	err = ocl_program_unpack_binary(prog, binaries[0], lengths[0]);
	if (err != CL_SUCCESS) {
		if (binary_status != NULL)
			binary_status[0] = err;
		pthread_mutex_destroy(&prog->lock);
		free(prog);
		if (errcode_ret != NULL)
			*errcode_ret = err;
		return NULL;
	}

	(void)clRetainContext(context);
	if (binary_status != NULL)
		binary_status[0] = CL_SUCCESS;
	if (errcode_ret != NULL)
		*errcode_ret = CL_SUCCESS;
	return prog;
}

CL_API_ENTRY cl_int CL_API_CALL
clBuildProgram(
	cl_program program,
	cl_uint num_devices,
	const cl_device_id *device_list,
	const char *options,
	void (CL_CALLBACK *pfn_notify)(cl_program, void *),
	void *user_data)
{
	char (*names)[OCL_FRONT_NAME_MAX];
	struct ocl_front_diagnostic diag;
	cl_context ctx;
	const struct gpu_native_properties *props;
	uint32_t count;
	uint32_t index;
	cl_int err;
	VkResult vres;

	if (program == NULL || program->magic != OCL_MAGIC_PROGRAM)
		return CL_INVALID_PROGRAM;
	if ((device_list == NULL && num_devices != 0U) ||
	    (device_list != NULL && num_devices == 0U))
		return CL_INVALID_VALUE;
	if (pfn_notify == NULL && user_data != NULL)
		return CL_INVALID_VALUE;

	ctx = program->context;
	if (device_list != NULL && (num_devices != 1U || device_list[0] != ctx->device))
		return CL_INVALID_DEVICE;
	if (ocl_context_is_lost(ctx))
		return CL_OUT_OF_RESOURCES;

	pthread_mutex_lock(&program->lock);
	program->build_log[0] = '\0';
	program->build_options[0] = '\0';
	if (options != NULL) {
		strncpy(program->build_options, options, sizeof(program->build_options) - 1U);
		program->build_options[sizeof(program->build_options) - 1U] = '\0';
	}

	props = &ctx->device->native_props;

	/* Compiles from SPIR-V IL when not already unpacked from a binary. */
	if (program->il_words != NULL) {
		ocl_program_clear_kernels(program);
		names = calloc(OCL_MAX_KERNELS, sizeof(*names));
		if (names == NULL) {
			pthread_mutex_unlock(&program->lock);
			return CL_OUT_OF_HOST_MEMORY;
		}
		memset(&diag, 0, sizeof(diag));
		count = 0U;
		if (ocl_front_list_kernels(program->il_words, program->il_word_count, names, OCL_MAX_KERNELS, &count, &diag) != 0 || count == 0U) {
			free(names);
			snprintf(program->build_log, sizeof(program->build_log), "%s",
			    diag.message[0] != '\0' ? diag.message : "no OpenCL kernels found in SPIR-V module");
			program->build_status = CL_BUILD_ERROR;
			pthread_mutex_unlock(&program->lock);
			if (pfn_notify != NULL)
				pfn_notify(program, user_data);
			return CL_BUILD_PROGRAM_FAILURE;
		}

		for (index = 0U; index < count; index++) {
			struct ocl_program_kernel *k;
			char errbuf[256];

			k = &program->kernels[index];
			memset(k, 0, sizeof(*k));
			errbuf[0] = '\0';
			if (ocl_native_compile_spirv(program->il_words, program->il_word_count, names[index],
			    props, &k->info, &k->blob, &k->blob_bytes, errbuf, sizeof(errbuf)) != 0) {
				snprintf(program->build_log, sizeof(program->build_log), "kernel '%s': %s",
				    names[index], errbuf[0] != '\0' ? errbuf : "compilation failed");
				free(names);
				ocl_program_clear_kernels(program);
				program->build_status = CL_BUILD_ERROR;
				pthread_mutex_unlock(&program->lock);
				if (pfn_notify != NULL)
					pfn_notify(program, user_data);
				return CL_BUILD_PROGRAM_FAILURE;
			}
			program->kernel_count = index + 1U;
		}
		free(names);

		err = ocl_program_pack_binary(program);
		if (err != CL_SUCCESS) {
			ocl_program_clear_kernels(program);
			program->build_status = CL_BUILD_ERROR;
			pthread_mutex_unlock(&program->lock);
			return err;
		}
	}

	/* Creates a Vulkan native compute pipeline for every kernel blob. */
	for (index = 0U; index < program->kernel_count; index++) {
		if (program->kernels[index].pipeline != VK_NULL_HANDLE)
			continue;
		pthread_mutex_lock(&ctx->lock);
		if (ctx->lost != 0) {
			pthread_mutex_unlock(&ctx->lock);
			program->build_status = CL_BUILD_ERROR;
			pthread_mutex_unlock(&program->lock);
			return CL_OUT_OF_RESOURCES;
		}
		vres = ctx->fn_create_pipeline(ctx->vk_device,
		    program->kernels[index].blob_bytes,
		    program->kernels[index].blob,
		    NULL,
		    &program->kernels[index].pipeline);
		pthread_mutex_unlock(&ctx->lock);
		if (vres != VK_SUCCESS) {
			snprintf(program->build_log, sizeof(program->build_log),
			    "vkCreateNativePipelineZEDBSD failed for '%s' (VkResult %d)",
			    program->kernels[index].info.name, (int)vres);
			program->build_status = CL_BUILD_ERROR;
			pthread_mutex_unlock(&program->lock);
			if (pfn_notify != NULL)
				pfn_notify(program, user_data);
			if (vres == VK_ERROR_DEVICE_LOST)
				ocl_context_mark_lost(ctx);
			if (vres == VK_ERROR_OUT_OF_HOST_MEMORY)
				return CL_OUT_OF_HOST_MEMORY;
			if (vres == VK_ERROR_OUT_OF_DEVICE_MEMORY || vres == VK_ERROR_DEVICE_LOST)
				return CL_OUT_OF_RESOURCES;
			return CL_BUILD_PROGRAM_FAILURE;
		}
	}

	program->build_status = CL_BUILD_SUCCESS;
	pthread_mutex_unlock(&program->lock);

	if (pfn_notify != NULL)
		pfn_notify(program, user_data);
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clGetProgramInfo(
	cl_program program,
	cl_program_info param_name,
	size_t param_value_size,
	void *param_value,
	size_t *param_value_size_ret)
{
	cl_uint u32;
	size_t sz;
	size_t used;
	uint32_t index;
	char names_buf[OCL_MAX_KERNELS * 64U];
	unsigned char **ptrs;
	cl_int err;

	if (program == NULL || program->magic != OCL_MAGIC_PROGRAM)
		return CL_INVALID_PROGRAM;

	pthread_mutex_lock(&program->lock);
	switch (param_name) {
	case CL_PROGRAM_REFERENCE_COUNT:
		u32 = program->refcount;
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	case CL_PROGRAM_CONTEXT:
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info(&program->context, sizeof(program->context), param_value_size, param_value, param_value_size_ret);
	case CL_PROGRAM_NUM_DEVICES:
		u32 = 1U;
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	case CL_PROGRAM_DEVICES:
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info(&program->context->device, sizeof(program->context->device), param_value_size, param_value, param_value_size_ret);
	case CL_PROGRAM_SOURCE:
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info("", 1U, param_value_size, param_value, param_value_size_ret);
	case CL_PROGRAM_IL:
		if (program->il_words == NULL) {
			pthread_mutex_unlock(&program->lock);
			return ocl_copy_info(NULL, 0U, param_value_size, param_value, param_value_size_ret);
		}
		err = ocl_copy_info(program->il_words, program->il_word_count * 4U, param_value_size, param_value, param_value_size_ret);
		pthread_mutex_unlock(&program->lock);
		return err;
	case CL_PROGRAM_BINARY_SIZES:
		sz = program->binary_bytes;
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info(&sz, sizeof(sz), param_value_size, param_value, param_value_size_ret);
	case CL_PROGRAM_BINARIES:
		if (param_value_size_ret != NULL)
			*param_value_size_ret = sizeof(unsigned char *);
		if (param_value != NULL) {
			if (param_value_size < sizeof(unsigned char *)) {
				pthread_mutex_unlock(&program->lock);
				return CL_INVALID_VALUE;
			}
			ptrs = (unsigned char **)param_value;
			if (ptrs[0] != NULL && program->binary != NULL && program->binary_bytes != 0U)
				memcpy(ptrs[0], program->binary, program->binary_bytes);
		}
		pthread_mutex_unlock(&program->lock);
		return CL_SUCCESS;
	case CL_PROGRAM_NUM_KERNELS:
		if (program->build_status != CL_BUILD_SUCCESS) {
			pthread_mutex_unlock(&program->lock);
			return CL_INVALID_PROGRAM_EXECUTABLE;
		}
		sz = (size_t)program->kernel_count;
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info(&sz, sizeof(sz), param_value_size, param_value, param_value_size_ret);
	case CL_PROGRAM_KERNEL_NAMES:
		if (program->build_status != CL_BUILD_SUCCESS) {
			pthread_mutex_unlock(&program->lock);
			return CL_INVALID_PROGRAM_EXECUTABLE;
		}
		used = 0U;
		names_buf[0] = '\0';
		for (index = 0U; index < program->kernel_count; index++) {
			size_t nlen;

			if (index != 0U && used + 1U < sizeof(names_buf))
				names_buf[used++] = ';';
			nlen = strlen(program->kernels[index].info.name);
			if (used + nlen >= sizeof(names_buf))
				nlen = sizeof(names_buf) - 1U - used;
			memcpy(names_buf + used, program->kernels[index].info.name, nlen);
			used += nlen;
			names_buf[used] = '\0';
		}
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info(names_buf, used + 1U, param_value_size, param_value, param_value_size_ret);
	default:
		pthread_mutex_unlock(&program->lock);
		return CL_INVALID_VALUE;
	}
}

CL_API_ENTRY cl_int CL_API_CALL
clGetProgramBuildInfo(
	cl_program program,
	cl_device_id device,
	cl_program_build_info param_name,
	size_t param_value_size,
	void *param_value,
	size_t *param_value_size_ret)
{
	cl_build_status st;
	cl_program_binary_type btype;
	cl_int err;

	if (program == NULL || program->magic != OCL_MAGIC_PROGRAM)
		return CL_INVALID_PROGRAM;
	if (device != program->context->device)
		return CL_INVALID_DEVICE;

	pthread_mutex_lock(&program->lock);
	switch (param_name) {
	case CL_PROGRAM_BUILD_STATUS:
		st = program->build_status;
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info(&st, sizeof(st), param_value_size, param_value, param_value_size_ret);
	case CL_PROGRAM_BUILD_OPTIONS:
		err = ocl_copy_info(program->build_options, strlen(program->build_options) + 1U, param_value_size, param_value, param_value_size_ret);
		pthread_mutex_unlock(&program->lock);
		return err;
	case CL_PROGRAM_BUILD_LOG:
		err = ocl_copy_info(program->build_log, strlen(program->build_log) + 1U, param_value_size, param_value, param_value_size_ret);
		pthread_mutex_unlock(&program->lock);
		return err;
	case CL_PROGRAM_BINARY_TYPE:
		btype = (program->build_status == CL_BUILD_SUCCESS) ?
		    CL_PROGRAM_BINARY_TYPE_EXECUTABLE : CL_PROGRAM_BINARY_TYPE_NONE;
		pthread_mutex_unlock(&program->lock);
		return ocl_copy_info(&btype, sizeof(btype), param_value_size, param_value, param_value_size_ret);
	default:
		pthread_mutex_unlock(&program->lock);
		return CL_INVALID_VALUE;
	}
}

CL_API_ENTRY cl_int CL_API_CALL
clRetainProgram(
	cl_program program)
{
	if (program == NULL || program->magic != OCL_MAGIC_PROGRAM)
		return CL_INVALID_PROGRAM;

	pthread_mutex_lock(&program->lock);
	program->refcount++;
	pthread_mutex_unlock(&program->lock);
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clReleaseProgram(
	cl_program program)
{
	uint32_t remaining;
	cl_context ctx;

	if (program == NULL || program->magic != OCL_MAGIC_PROGRAM)
		return CL_INVALID_PROGRAM;

	pthread_mutex_lock(&program->lock);
	if (program->refcount > 0U)
		program->refcount--;
	remaining = program->refcount;
	pthread_mutex_unlock(&program->lock);

	if (remaining == 0U) {
		ctx = program->context;
		program->magic = 0U;
		ocl_program_clear_kernels(program);
		free(program->il_words);
		free(program->binary);
		pthread_mutex_destroy(&program->lock);
		free(program);
		(void)clReleaseContext(ctx);
	}
	return CL_SUCCESS;
}
