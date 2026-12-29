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

static void ocl_bin_put_u32(uint8_t *dst, uint32_t value);
static uint32_t ocl_bin_get_u32(const uint8_t *src);
static int ocl_bin_validate_kernel(const struct ocl_front_kernel_info *info, const struct gpu_native_properties *props);
static void ocl_program_clear_kernels(cl_program prog);
static cl_int ocl_program_pack_binary(cl_program prog);
static cl_int ocl_program_unpack_binary(cl_program prog, const uint8_t *data, size_t len);

/* Encodes one 32-bit unsigned integer in little-endian byte order. */
static void
ocl_bin_put_u32(
	uint8_t *dst,
	uint32_t value)
{
	dst[0] = (uint8_t)(value & 0xffU);
	dst[1] = (uint8_t)((value >> 8) & 0xffU);
	dst[2] = (uint8_t)((value >> 16) & 0xffU);
	dst[3] = (uint8_t)((value >> 24) & 0xffU);
}

/* Decodes one 32-bit unsigned integer from little-endian byte order. */
static uint32_t
ocl_bin_get_u32(
	const uint8_t *src)
{
	uint32_t value;

	value = (uint32_t)src[0];
	value |= (uint32_t)src[1] << 8;
	value |= (uint32_t)src[2] << 16;
	value |= (uint32_t)src[3] << 24;
	return value;
}

/* Validates every unpacked kernel metadata and argument field without overflow. */
static int
ocl_bin_validate_kernel(
	const struct ocl_front_kernel_info *info,
	const struct gpu_native_properties *props)
{
	const struct ocl_front_arg *arg;
	uint64_t invocations;
	uint32_t required;
	uint32_t axis;
	uint32_t idx;
	uint32_t ptr_bytes;
	uint32_t expected_size;

	/* Kernel name must be non-empty and NUL-terminated within the fixed buffer. */
	if (memchr(info->name, '\0', OCL_FRONT_NAME_MAX) == NULL || info->name[0] == '\0')
		return -1;

	/* Checks argument count, push-data bounds, shared memory, and barrier flag. */
	if (info->arg_count > OCL_FRONT_MAX_ARGS)
		return -1;
	if (info->push_bytes < OCL_FRONT_PUSH_ARGS_OFFSET ||
	    (info->push_bytes & 3U) != 0U ||
	    info->push_bytes > OCL_MAX_PUSH_BYTES ||
	    info->push_bytes > props->max_push_bytes)
		return -1;
	if (info->shared_bytes > props->max_shared_bytes)
		return -1;
	if (info->uses_barrier > 1U)
		return -1;

	/* Checks required_local_size is either all zero or within device workgroup ceilings. */
	required = info->required_local_size[0] |
	    info->required_local_size[1] |
	    info->required_local_size[2];
	if (required != 0U) {
		invocations = 1ULL;
		for (axis = 0U; axis < 3U; axis++) {
			if (info->required_local_size[axis] == 0U)
				return -1;
			if (props->max_local_size[axis] != 0U &&
			    info->required_local_size[axis] > props->max_local_size[axis])
				return -1;
			invocations *= (uint64_t)info->required_local_size[axis];
			if (props->max_local_invocations != 0U &&
			    invocations > (uint64_t)props->max_local_invocations)
				return -1;
		}
	}

	/* Validates every argument descriptor's kind, size and push offset without 32-bit wrap. */
	ptr_bytes = props->address_bits / 8U;
	for (idx = 0U; idx < info->arg_count; idx++) {
		arg = &info->args[idx];
		if (memchr(arg->name, '\0', OCL_FRONT_NAME_MAX) == NULL)
			return -1;
		if (arg->is_float > 1U || arg->is_const > 1U)
			return -1;

		if (arg->kind == OCL_ARG_GLOBAL_PTR) {
			if (arg->size != ptr_bytes || (arg->size != 4U && arg->size != 8U))
				return -1;
			if (arg->align != arg->size)
				return -1;
			if (arg->push_offset < OCL_FRONT_PUSH_ARGS_OFFSET ||
			    arg->push_offset > info->push_bytes ||
			    arg->size > info->push_bytes - arg->push_offset ||
			    arg->push_offset > OCL_MAX_PUSH_BYTES ||
			    arg->size > OCL_MAX_PUSH_BYTES - arg->push_offset)
				return -1;
		} else if (arg->kind == OCL_ARG_VALUE) {
			if (arg->components < 1U || arg->components > 4U)
				return -1;
			if (arg->bits != 8U && arg->bits != 16U && arg->bits != 32U && arg->bits != 64U)
				return -1;
			expected_size = ((arg->components == 3U) ? 4U : arg->components) * (arg->bits / 8U);
			if (arg->size != expected_size || arg->size > OCL_MAX_PUSH_BYTES)
				return -1;
			if (arg->align != (arg->bits / 8U))
				return -1;
			if (arg->push_offset < OCL_FRONT_PUSH_ARGS_OFFSET ||
			    arg->push_offset > info->push_bytes ||
			    arg->size > info->push_bytes - arg->push_offset ||
			    arg->push_offset > OCL_MAX_PUSH_BYTES ||
			    arg->size > OCL_MAX_PUSH_BYTES - arg->push_offset)
				return -1;
		} else if (arg->kind == OCL_ARG_LOCAL_PTR) {
			if (arg->push_offset != 0U) {
				if (arg->push_offset < OCL_FRONT_PUSH_ARGS_OFFSET ||
				    arg->push_offset > info->push_bytes ||
				    4U > info->push_bytes - arg->push_offset)
					return -1;
			}
		} else {
			return -1;
		}
	}

	/* Succeeded: all metadata fields lie within device and push limits. */
	return 0;
}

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

/* Serializes all compiled kernels of prog into the fixed-width LE OCLB v2 container. */
static cl_int
ocl_program_pack_binary(
	cl_program prog)
{
	const struct gpu_native_properties *props;
	const struct ocl_front_kernel_info *info;
	const struct ocl_front_arg *arg;
	uint8_t *buf;
	uint8_t *krec;
	uint8_t *arec;
	uint64_t kernels_end;
	uint64_t args_end;
	uint64_t blob_start;
	uint64_t total;
	uint64_t arg_off;
	uint64_t blob_off;
	uint64_t aligned;
	uint64_t abytes;
	uint32_t index;
	uint32_t aidx;

	props = &prog->context->device->native_props;
	kernels_end = (uint64_t)OCL_BIN_HEADER_BYTES + (uint64_t)prog->kernel_count * (uint64_t)OCL_BIN_KERNEL_BYTES;

	/* Computes total size of argument records and 64-byte-aligned blobs without overflow. */
	args_end = kernels_end;
	for (index = 0U; index < prog->kernel_count; index++) {
		abytes = (uint64_t)prog->kernels[index].info.arg_count * (uint64_t)OCL_BIN_ARG_BYTES;
		if (abytes > (uint64_t)UINT32_MAX - args_end)
			return CL_OUT_OF_HOST_MEMORY;
		args_end += abytes;
	}
	blob_start = (args_end + 63ULL) & ~63ULL;
	if (blob_start > (uint64_t)UINT32_MAX)
		return CL_OUT_OF_HOST_MEMORY;

	total = blob_start;
	for (index = 0U; index < prog->kernel_count; index++) {
		aligned = ((uint64_t)prog->kernels[index].blob_bytes + 63ULL) & ~63ULL;
		if (aligned > (uint64_t)UINT32_MAX - total)
			return CL_OUT_OF_HOST_MEMORY;
		total += aligned;
	}

	buf = calloc(1U, (size_t)total);
	if (buf == NULL)
		return CL_OUT_OF_HOST_MEMORY;

	/* Writes the 32-byte fixed-width little-endian file header. */
	ocl_bin_put_u32(buf + 0U, OCL_BIN_MAGIC);
	ocl_bin_put_u32(buf + 4U, OCL_BIN_VERSION);
	ocl_bin_put_u32(buf + 8U, props->isa_family);
	ocl_bin_put_u32(buf + 12U, props->isa_version);
	ocl_bin_put_u32(buf + 16U, props->abi_version);
	ocl_bin_put_u32(buf + 20U, prog->kernel_count);
	ocl_bin_put_u32(buf + 24U, (uint32_t)total);
	ocl_bin_put_u32(buf + 28U, 0U);

	/* Writes each kernel table entry, its argument records, and its native blob. */
	arg_off = kernels_end;
	blob_off = blob_start;
	for (index = 0U; index < prog->kernel_count; index++) {
		info = &prog->kernels[index].info;
		krec = buf + OCL_BIN_HEADER_BYTES + (size_t)index * OCL_BIN_KERNEL_BYTES;
		memcpy(krec, info->name, OCL_FRONT_NAME_MAX);
		krec[OCL_FRONT_NAME_MAX - 1U] = '\0';
		ocl_bin_put_u32(krec + 128U, info->arg_count);
		ocl_bin_put_u32(krec + 132U, info->push_bytes);
		ocl_bin_put_u32(krec + 136U, info->shared_bytes);
		ocl_bin_put_u32(krec + 140U, info->required_local_size[0]);
		ocl_bin_put_u32(krec + 144U, info->required_local_size[1]);
		ocl_bin_put_u32(krec + 148U, info->required_local_size[2]);
		ocl_bin_put_u32(krec + 152U, info->uses_barrier);
		ocl_bin_put_u32(krec + 156U, info->arg_count != 0U ? (uint32_t)arg_off : 0U);
		ocl_bin_put_u32(krec + 160U, (uint32_t)blob_off);
		ocl_bin_put_u32(krec + 164U, (uint32_t)prog->kernels[index].blob_bytes);

		for (aidx = 0U; aidx < info->arg_count; aidx++) {
			arg = &info->args[aidx];
			arec = buf + (size_t)arg_off + (size_t)aidx * OCL_BIN_ARG_BYTES;
			memcpy(arec, arg->name, OCL_FRONT_NAME_MAX);
			arec[OCL_FRONT_NAME_MAX - 1U] = '\0';
			ocl_bin_put_u32(arec + 128U, (uint32_t)arg->kind);
			ocl_bin_put_u32(arec + 132U, arg->push_offset);
			ocl_bin_put_u32(arec + 136U, arg->size);
			ocl_bin_put_u32(arec + 140U, arg->align);
			ocl_bin_put_u32(arec + 144U, arg->bits);
			ocl_bin_put_u32(arec + 148U, arg->components);
			ocl_bin_put_u32(arec + 152U, arg->is_float);
			ocl_bin_put_u32(arec + 156U, arg->is_const);
		}
		arg_off += (uint64_t)info->arg_count * (uint64_t)OCL_BIN_ARG_BYTES;

		memcpy(buf + (size_t)blob_off, prog->kernels[index].blob, prog->kernels[index].blob_bytes);
		blob_off += ((uint64_t)prog->kernels[index].blob_bytes + 63ULL) & ~63ULL;
	}

	free(prog->binary);
	prog->binary = buf;
	prog->binary_bytes = (size_t)total;
	return CL_SUCCESS;
}

/* Validates and unpacks a fixed-width LE OCLB v2 binary against the context device. */
static cl_int
ocl_program_unpack_binary(
	cl_program prog,
	const uint8_t *data,
	size_t len)
{
	const struct gpu_native_properties *props;
	struct ocl_front_kernel_info info;
	struct ocl_front_arg *arg;
	const uint8_t *krec;
	const uint8_t *arec;
	uint8_t *copy;
	uint32_t magic;
	uint32_t version;
	uint32_t isa_family;
	uint32_t isa_version;
	uint32_t abi_version;
	uint32_t kernel_count;
	uint32_t total_bytes;
	uint32_t reserved;
	uint32_t args_offset;
	uint32_t blob_offset;
	uint32_t blob_bytes;
	uint32_t index;
	uint32_t aidx;
	uint64_t kernels_end;
	uint64_t args_bytes;

	if (len < OCL_BIN_HEADER_BYTES || len > (size_t)UINT32_MAX)
		return CL_INVALID_BINARY;

	/* Decodes and checks the 32-byte container header (refusing older versions). */
	magic = ocl_bin_get_u32(data + 0U);
	version = ocl_bin_get_u32(data + 4U);
	isa_family = ocl_bin_get_u32(data + 8U);
	isa_version = ocl_bin_get_u32(data + 12U);
	abi_version = ocl_bin_get_u32(data + 16U);
	kernel_count = ocl_bin_get_u32(data + 20U);
	total_bytes = ocl_bin_get_u32(data + 24U);
	reserved = ocl_bin_get_u32(data + 28U);

	props = &prog->context->device->native_props;
	if (magic != OCL_BIN_MAGIC ||
	    version != OCL_BIN_VERSION ||
	    reserved != 0U ||
	    isa_family != props->isa_family ||
	    isa_version != props->isa_version ||
	    abi_version != props->abi_version ||
	    kernel_count == 0U ||
	    kernel_count > OCL_MAX_KERNELS ||
	    (uint64_t)total_bytes != (uint64_t)len)
		return CL_INVALID_BINARY;

	kernels_end = (uint64_t)OCL_BIN_HEADER_BYTES + (uint64_t)kernel_count * (uint64_t)OCL_BIN_KERNEL_BYTES;
	if (kernels_end > (uint64_t)len)
		return CL_INVALID_BINARY;

	/* Unpacks and strictly validates every kernel record, its arguments, and its blob. */
	for (index = 0U; index < kernel_count; index++) {
		krec = data + OCL_BIN_HEADER_BYTES + (size_t)index * OCL_BIN_KERNEL_BYTES;
		memset(&info, 0, sizeof(info));
		memcpy(info.name, krec, OCL_FRONT_NAME_MAX);
		info.arg_count = ocl_bin_get_u32(krec + 128U);
		info.push_bytes = ocl_bin_get_u32(krec + 132U);
		info.shared_bytes = ocl_bin_get_u32(krec + 136U);
		info.required_local_size[0] = ocl_bin_get_u32(krec + 140U);
		info.required_local_size[1] = ocl_bin_get_u32(krec + 144U);
		info.required_local_size[2] = ocl_bin_get_u32(krec + 148U);
		info.uses_barrier = ocl_bin_get_u32(krec + 152U);
		args_offset = ocl_bin_get_u32(krec + 156U);
		blob_offset = ocl_bin_get_u32(krec + 160U);
		blob_bytes = ocl_bin_get_u32(krec + 164U);

		/* Validates argument table bounds without overflow. */
		if (info.arg_count > OCL_FRONT_MAX_ARGS) {
			ocl_program_clear_kernels(prog);
			return CL_INVALID_BINARY;
		}
		if (info.arg_count != 0U) {
			args_bytes = (uint64_t)info.arg_count * (uint64_t)OCL_BIN_ARG_BYTES;
			if ((uint64_t)args_offset < kernels_end ||
			    (uint64_t)args_offset > (uint64_t)len ||
			    args_bytes > (uint64_t)len - (uint64_t)args_offset) {
				ocl_program_clear_kernels(prog);
				return CL_INVALID_BINARY;
			}
			for (aidx = 0U; aidx < info.arg_count; aidx++) {
				arec = data + (size_t)args_offset + (size_t)aidx * OCL_BIN_ARG_BYTES;
				arg = &info.args[aidx];
				memcpy(arg->name, arec, OCL_FRONT_NAME_MAX);
				arg->kind = (enum ocl_front_arg_kind)ocl_bin_get_u32(arec + 128U);
				arg->push_offset = ocl_bin_get_u32(arec + 132U);
				arg->size = ocl_bin_get_u32(arec + 136U);
				arg->align = ocl_bin_get_u32(arec + 140U);
				arg->bits = ocl_bin_get_u32(arec + 144U);
				arg->components = ocl_bin_get_u32(arec + 148U);
				arg->is_float = ocl_bin_get_u32(arec + 152U);
				arg->is_const = ocl_bin_get_u32(arec + 156U);
			}
		} else if (args_offset != 0U &&
			   ((uint64_t)args_offset < kernels_end || (uint64_t)args_offset > (uint64_t)len)) {
			ocl_program_clear_kernels(prog);
			return CL_INVALID_BINARY;
		}

		/* Validates blob bounds and every unpacked metadata/argument number. */
		if (blob_bytes < sizeof(struct gpu_native_program) ||
		    (uint64_t)blob_offset < kernels_end ||
		    (uint64_t)blob_offset > (uint64_t)len ||
		    (uint64_t)blob_bytes > (uint64_t)len - (uint64_t)blob_offset) {
			ocl_program_clear_kernels(prog);
			return CL_INVALID_BINARY;
		}
		if (ocl_bin_validate_kernel(&info, props) != 0) {
			ocl_program_clear_kernels(prog);
			return CL_INVALID_BINARY;
		}

		copy = malloc(blob_bytes);
		if (copy == NULL) {
			ocl_program_clear_kernels(prog);
			return CL_OUT_OF_HOST_MEMORY;
		}
		memcpy(copy, data + blob_offset, blob_bytes);
		prog->kernels[index].info = info;
		prog->kernels[index].blob = copy;
		prog->kernels[index].blob_bytes = blob_bytes;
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
	if (program->attached_kernels != 0U) {
		pthread_mutex_unlock(&program->lock);
		return CL_INVALID_OPERATION;
	}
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
	size_t names_len;
	size_t nlen;
	uint32_t index;
	char *names_buf;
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
		names_len = 1U;
		for (index = 0U; index < program->kernel_count; index++) {
			if (index != 0U)
				names_len++;
			names_len += strlen(program->kernels[index].info.name);
		}
		names_buf = malloc(names_len);
		if (names_buf == NULL) {
			pthread_mutex_unlock(&program->lock);
			return CL_OUT_OF_HOST_MEMORY;
		}
		used = 0U;
		names_buf[0] = '\0';
		for (index = 0U; index < program->kernel_count; index++) {
			if (index != 0U)
				names_buf[used++] = ';';
			nlen = strlen(program->kernels[index].info.name);
			memcpy(names_buf + used, program->kernels[index].info.name, nlen);
			used += nlen;
			names_buf[used] = '\0';
		}
		pthread_mutex_unlock(&program->lock);
		err = ocl_copy_info(names_buf, used + 1U, param_value_size, param_value, param_value_size_ret);
		free(names_buf);
		return err;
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
